/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2025 Electronic Arts Inc.
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#include "Lib/ParallelSkinning.h"
#include "WWMath/matrix3d.h"
#include "WWMath/vp.h"
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
#include "WW3D2/NativeRawPose.h"
#if !defined(_M_ARM64EC)
#include "WW3D2/NativeBonePilot.h"
#include "WW3D2/NativePosePage.h"
#include "WW3D2/NativePlayerVisit.h"
#if defined(RTS_HAS_SCENE_DEFAULTS) && (defined(_CPPRTTI) || defined(__cpp_rtti))
#include "W3DDevice/GameClient/W3DDynamicLight.h"
#endif
#if defined(RTS_HAS_POSE_WIDE)
#include "WW3D2/NativePoseWide.h"
#endif
#endif
#include "WW3D2/NativeHierarchy.h"
#include "WW3D2/NativeSkinReuse.h"
#include "WW3D2/NativeSkinPacking.h"
#include "WW3D2/NativeSkinBatch.h"
#if defined(RTS_HAS_SKIN_STREAM)
#include "WW3D2/NativeSkinStream.h"
#include "WW3D2/NativeSkinSpans.h"
#include "WW3D2/NativeSkinAhead.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#include <atomic>
#include <chrono>
#include <functional>
#include <new>
#include "WWLib/vector.h"
#endif
#include "../TestSupport/LocalCapacityTestLane.h"

#include <stdio.h>
#include <string.h>
#include <vector>

#if defined(_WIN32) && defined(_MSC_VER) && _MSC_VER < 1300 && defined(_M_IX86)
#include <float.h>
#endif

#if !defined(_MSC_VER) || _MSC_VER >= 1300
#include <thread>
#if defined(_WIN32)
#include <float.h>
#include <xmmintrin.h>
#endif
#if defined(RTS_BUILD_CORE_EXTRAS)
extern "C" void rts_skinning_set_test_fault(unsigned fault, unsigned occurrence);
extern "C" void rts_job_system_set_test_fault(unsigned fault, unsigned occurrence);
extern "C" void rts_job_system_set_test_pause_mask(unsigned mask);
extern "C" bool rts_job_system_wait_for_test_pause(unsigned point, unsigned timeout);
extern "C" void rts_job_system_release_test_pause(unsigned point);
#endif
#endif

namespace
{
#if defined(_WIN32) && defined(_MSC_VER) && _MSC_VER < 1300 && defined(_M_IX86)
class GameFloatingPointModeGuard
{
public:
	GameFloatingPointModeGuard() : m_previous(_controlfp(0, 0))
	{
		// Match GameLogic::setFPMode for the VC6 WWMath differential oracle.
		_fpreset();
		_controlfp(_PC_24 | _RC_NEAR, _MCW_PC | _MCW_RC);
	}
	~GameFloatingPointModeGuard()
	{
		_controlfp(m_previous, _MCW_PC | _MCW_RC);
	}

private:
	unsigned m_previous;
	GameFloatingPointModeGuard(const GameFloatingPointModeGuard &);
	GameFloatingPointModeGuard &operator=(const GameFloatingPointModeGuard &);
};
#endif

int check(bool value, const char *message)
{
	if (value) return 0;
	fprintf(stderr, "FAIL: %s\n", message);
	return 1;
}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
bool nativeSettingExpected(const char *name)
{
	const char *setting = std::getenv(name);
	return setting ? !strcmp(setting, "1") : rts::performance::UseNativeDefaults();
}

#if defined(RTS_HAS_SCENE_DEFAULTS) && !defined(_M_ARM64EC) && (defined(_CPPRTTI) || defined(__cpp_rtti))
// Each scenario runs in a fresh process because the render choices are cached.
int sceneDefaultsParity(const char *scenario)
{
	struct Case {
		const char *name;
		bool selectTitle;
		const char *master, *light, *hint, *visits;
		bool title, lightOn, hintOn, visitsOn;
	};
	const Case cases[] = {
		{"tool", false, "", "", "", "", false, false, false, false},
		{"tool_explicit", false, "", "1", "1", "1", false, false, false, true},
		{"defaults", true, "", "", "", "", true, true, true, true},
		{"selected", true, "1", "", "", "", true, true, true, true},
		{"explicit", true, "1", "1", "1", "1", true, true, true, true},
		{"light_off", true, "1", "0", "", "", true, false, true, true},
		{"hint_off", true, "1", "", "0", "", true, true, false, true},
		{"light_invalid", true, "1", "10", "", "", true, false, true, true},
		{"hint_invalid", true, "1", "", "10", "", true, true, false, true},
		{"visits_off", true, "1", "", "", "0", true, true, false, false},
		{"visits_invalid", true, "1", "", "", "10", true, true, false, false},
		{"master_off", true, "0", "1", "1", "1", false, false, false, true},
		{"master_invalid", true, "10", "1", "1", "1", false, false, false, true},
	};
	for (const auto &test : cases) {
		if (strcmp(test.name, scenario)) continue;
		if (_putenv_s("RTS_ZH_OPTIMIZATIONS", test.master) ||
			_putenv_s("RTS_SCENE_REUSE", test.light) ||
			_putenv_s("RTS_SCENE_HINT_REUSE", test.hint) ||
			_putenv_s("RTS_VISIT_STREAM", test.visits))
			return check(false, "set isolated scene startup controls");
		int result = check(!rts::performance::UseNativeDefaults() &&
			!W3DSceneLightTracking::tracking() && !rts::render::PlayerHintReuseEnabled(),
			"scene reuse stays off before native title selection");
		if (test.selectTitle) rts::performance::SelectZeroHourDefaults();
		result |= check(rts::performance::UseNativeDefaults() == test.title, "scene title selection");
		result |= check(W3DSceneLightTracking::tracking() == test.lightOn, "dynamic light reuse admission");
		result |= check(rts::render::PlayerVisitEnabled() == test.visitsOn, "player visit admission");
		result |= check(rts::render::PlayerHintReuseEnabled() == test.hintOn, "scene hint reuse admission");
		result |= check(!rts::performance::IsOne("") && !rts::performance::IsOne("0") &&
			!rts::performance::IsOne("10") && rts::performance::IsOne("1"),
			"option parser rejects empty, disabled and invalid values");
		if (test.title) {
			rts::performance::UseNativeDefaults() = false;
			result |= check(!W3DSceneLightTracking::tracking() && !rts::render::PlayerHintReuseEnabled(),
				"scene controls honor title deselection even after caching");
			rts::performance::UseNativeDefaults() = true;
			result |= check(W3DSceneLightTracking::tracking() == test.lightOn &&
				rts::render::PlayerHintReuseEnabled() == test.hintOn,
				"scene controls retain their selected startup values");
		}
		return result;
	}
	return check(false, "unknown scene startup scenario");
}
#endif

int hierarchyLeafParity()
{
	using namespace rts::animation;
	struct Node
	{
		virtual ~Node() {}
		Node *Parent = nullptr;
		bool Dirty = false;
		Node *Get_Container() const { return Parent; }
		bool Are_Sub_Object_Transforms_Dirty() const { return Dirty; }
	};
	struct Mesh : Node {};
	struct CallbackMesh : Mesh {};
	Node parent, root;
	Mesh mesh;
	CallbackMesh callback;
	int result = 0;
	result |= check(!IsPlainMesh<Mesh>(static_cast<Node &>(callback)) && !IsPlainMesh<Mesh>(parent),
		"derived meshes and other callback types keep virtual updates");
#if defined(_CPPRTTI) || defined(__cpp_rtti)
	result |= check(IsPlainMesh<Mesh>(static_cast<Node &>(mesh)), "exact mesh leaf recognized at attachment");
#else
	result |= check(!IsPlainMesh<Mesh>(mesh), "no RTTI keeps virtual updates");
#endif
	result |= check(CleanMeshParent(true, &parent) && !CleanMeshParent(false, &parent) &&
		!CleanMeshParent(true, static_cast<Node *>(nullptr)), "only attached plain leaf may skip clean validation");
	parent.Dirty = true;
	result |= check(!CleanMeshParent(true, &parent), "dirty parent propagates changes");
	parent.Dirty = false;
	parent.Parent = &root;
	result |= check(!CleanMeshParent(true, &parent), "nested ownership keeps original validation");

	const unsigned long valid = 0x2000, visible = 0x0400;
	const Matrix3D identity(true);
	unsigned state = 0x83724ad1u;
	for (int i = 0; i < 4096; ++i) {
		Matrix3D source = identity;
		// Every element differs individually, including the sign of zero.
		// Later cases use arbitrary bit patterns to exercise exact copies.
		if (i >= 2 && i < 26) {
			const int lane = (i - 2) / 2;
			source[lane / 4][lane % 4] = -0.0f;
		} else if (i >= 26) {
			for (int lane = 0; lane < 12; ++lane) {
				state = state * 1664525u + 1013904223u;
				memcpy(&source[lane / 4][lane % 4], &state, sizeof(state));
			}
		}
		Matrix3D actual;
		bool isIdentity = false;
		const bool show = (i & 1) != 0;
		unsigned long bits = (state | valid) ^ (show ? visible : 0);
		unsigned long expected = bits & ~valid;
		if (show) expected |= visible;
		else expected &= ~visible;
		WriteMeshTransform(source, show, actual, isIdentity, bits, valid, visible);
		result |= check(!memcmp(&source, &actual, sizeof(source)) &&
			isIdentity == (memcmp(&source, &identity, sizeof(source)) == 0) && bits == expected,
			"leaf transform, identity, bounds and visibility match separate setters");
	}
	return result;
}

#if !defined(_M_ARM64EC)
int bonePilotParity()
{
	namespace pilot = rts::animation::bone_pilot;
	const auto baseline = pilot::Parse(nullptr, nullptr, nullptr);
	const auto active = pilot::Parse("1", "1", nullptr);
	const auto suppressed = pilot::Parse("2", "0", nullptr);
	const auto empty = pilot::Parse("", "", "");
	const auto malformed = pilot::Parse("20", "10", "01");
	int result = check(!baseline.stable && active.stable && !suppressed.stable && !malformed.stable &&
		empty.hints == pilot::Hints::Original && !empty.stable && !empty.trace &&
		!malformed.trace && malformed.hints == pilot::Hints::Original && pilot::Parse(nullptr, nullptr, "1").trace,
		"bone parser accepts only exact values");

	struct State {
		enum { TURRETS_VALID = 2, BARRELS_VALID = 8 };
		int m_validStuff = 0;
		struct Turret { int m_turretAngleBone, m_turretPitchBone; } m_turrets[2]{};
		bool m_hasRecoilBonesOrMuzzleFlashes[3]{};
	} state;
	state.m_turrets[1].m_turretAngleBone = 1;
	for (int valid : {2, 8, 10}) {
		state.m_validStuff = valid;
		for (int mask = 0; mask != 32; ++mask) {
			state.m_turrets[0] = {mask & 1, mask & 2};
			for (int slot = 0; slot < 3; ++slot)
				state.m_hasRecoilBonesOrMuzzleFlashes[slot] = (mask & (4 << slot)) != 0;
			const bool expected = ((valid & 2) && (mask & 3)) || ((valid & 8) && (mask & 28));
			result |= check(pilot::ShouldHint(state, baseline) && !pilot::ShouldHint(state, suppressed) &&
				pilot::ShouldHint(state, active) == expected, "only validated controls request a filtered hint");
		}
	}

	struct Pose {
		int changes = 0;
		void ControlChanged(int bone) { changes += bone; }
	};
	for (auto action : {pilot::Capture, pilot::Control}) {
		for (auto option : {baseline, active}) {
			Pose pose;
			result |= check(pilot::ShouldStore(action, true, pose, 7, option) && pose.changes == 7,
				"changed controls always invalidate the same bone and write");
			result |= check(pilot::ShouldStore(action, false, pose, 7, option) == !option.stable &&
				pose.changes == 7, "equal controls keep the original invalidation count");
		}
	}
	struct Pivot { Matrix3D CapTransform; bool WorldSpaceTranslation; } pivot{Matrix3D(true), false};
	result |= check(pilot::ControlChanged(pivot, pivot.CapTransform, true), "world-space flag alone changes the control");
	for (int lane = 0; lane < 12; ++lane) {
		for (unsigned bits : {0x80000000u, 0x7fc00001u, 0x7fc00002u}) {
			Matrix3D next = pivot.CapTransform;
			memcpy(&next[lane / 4][lane % 4], &bits, sizeof(bits));
			result |= check(pilot::ControlChanged(pivot, next, false), "control compares all bits including signed zero and NaN payloads");
			pivot.CapTransform = next;
			result |= check(!pilot::ControlChanged(pivot, next, false), "identical control is reusable");
		}
	}
	return result;
}
#endif

int firstBoneChildParity()
{
	struct Child
	{
		int References = 0;
		void Add_Ref() { ++References; }
		void Release_Ref() { --References; }
	} children[5];
	struct Node
	{
		Child *Model = nullptr;
		int BoneIndex = 0;
		bool operator==(const Node &) const = default;
	};
	struct Group : DynamicVectorClass<Node>
	{
		mutable int Reads = 0;
		Node &operator[](int i) { return DynamicVectorClass<Node>::operator[](i); }
		const Node &operator[](int i) const { ++Reads; return DynamicVectorClass<Node>::operator[](i); }
	} lods[2], additional;
	rts::animation::ClientBoneVisits<Child> lookup;
	int result = 0;
	auto reference = [&](int bone, int count) -> Child * {
		for (int i = 0; i <= count; ++i) {
			Group &group = i == count ? additional : lods[i];
			for (int j = 0; j < group.Count(); ++j)
				if (group[j].BoneIndex == bone) return group[j].Model;
		}
		return nullptr;
	};
	auto compare = [&](int bone, int count = 2) {
		Child *expected = reference(bone, count);
		Child *found = lookup.Acquire(bone, count, lods, additional);
		result |= check(found == expected && (!found || found->References == 1),
			"first child matches the ordered scan and acquires exactly one reference");
		if (found) found->Release_Ref();
	};
	auto visit = [&](int bone, int count = 2) {
		Child *expected = reference(bone, count);
		Child *found = lookup.AcquireClient(bone, count, lods, additional);
		result |= check(found == expected && (!found || found->References == 1),
			"owner muzzle lookup matches ordered scan and acquires one caller reference");
		if (found) found->Release_Ref();
	};

	for (int i = 0; i < 64; ++i) lookup.Add(lods[0], Node{&children[0], 1});
	lookup.Add(lods[1], Node{&children[1], 2});
	lookup.Add(lods[1], Node{&children[2], 2});
	lookup.Add(additional, Node{&children[3], 2});
	lookup.Add(additional, Node{&children[4], 10});
	compare(2);
	lods[0].Reads = lods[1].Reads = additional.Reads = 0;
	compare(2);
	result |= check(!lods[0].Reads && lods[1].Reads == 1 && !additional.Reads,
		"a repeated muzzle query reads only the indexed child");
	visit(2);
	visit(3); // Empty slot result.
	lods[0].Reads = lods[1].Reads = additional.Reads = 0;
	lookup.Prefetch();
	visit(2); visit(3);
	result |= check(!lods[0].Reads && !lods[1].Reads && !additional.Reads,
		"repeated owner visits bypass all LOD and attachment storage, including misses");
	visit(10); visit(2); visit(18); visit(2); // Same slot, distinct keys.
	compare(10); compare(2); compare(18); // Collisions, including a missing bone.
	lods[1][0].Model = &children[4];
	compare(2); // Same coordinates, different live pointer.
	lookup.Invalidate();
	visit(2);
	lookup.Add(lods[0], Node{&children[0], 2});
	compare(2); // A new earlier match supersedes the still-live later one.
	visit(2);
	lookup.Add(lods[0], Node{&children[2], 2});
	compare(2); visit(2);
	lookup.Remove(lods[0], 0);
	compare(2); // Index 64 still matches bone 2, but its first child shifted to 63.
	visit(2);
	lods[0][63].Model = nullptr;
	compare(2); // A null first match must mask live matches in later groups.
	lookup.Invalidate(); // The owner clears before detach callbacks, which may visit again.
	visit(2); visit(2);
	lookup.Remove(lods[0], 63);
	visit(2);
	lookup.Remove(lods[0], 63);
	visit(2);
	lookup.Remove(lods[1], 0);
	visit(2);
	lookup.Remove(lods[1], 0);
	compare(2); compare(2); visit(2);
	// Simulate removal while the caller is inside the child's virtual Set_Hidden.
	Child *held = lookup.AcquireClient(2, 2, lods, additional);
	lookup.Remove(additional, 0);
	visit(2);
	result |= check(held == &children[3] && held->References == 1,
		"detach drops the alias and preserves the in-flight caller reference");
	if (held) held->Release_Ref();
	lookup.Add(additional, Node{&children[3], 2});
	visit(2); // Previous negative result was invalidated.
	lookup.Remove(additional, 0);
	lookup.Add(additional, Node{&children[4], 10});
	lookup.Invalidate(); // Replace the LOD array with zero LODs.
	compare(10, 0); compare(10, 0); visit(10, 0);
	lookup.Remove(additional, 0);
	compare(10, 0); compare(2, 0); visit(10, 0); visit(2, 0);
	for (const auto &child : children)
		result |= check(child.References == 0, "bone lookup owns no children");
	return result;
}

int shadowCasterEpochParity()
{
	using namespace rts::animation;
	using Epoch = ShadowCasterEpoch;
	static_assert(sizeof(Epoch) == sizeof(unsigned long long));
	const bool title = rts::performance::UseNativeDefaults();
	rts::performance::UseNativeDefaults() = false;
	int result = check(!Epoch::Enabled() && !Epoch::RetainEnabled(), "caster generations require the Zero Hour title");
#if !defined(_M_ARM64EC) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	rts::performance::UseNativeDefaults() = true;
	result |= check(Epoch::Enabled() == nativeSettingExpected("RTS_CASTER_EPOCHS"),
		"caster generations respect the title default and explicit overrides");
	result |= check(Epoch::RetainEnabled() == (Epoch::Enabled() && nativeSettingExpected("RTS_CASTER_LANE") &&
		std::getenv("RTS_CASTER_RETAIN") && nativeSettingExpected("RTS_CASTER_RETAIN")),
		"caster retention requires an exact opt-in and enabled lane");
#endif
	rts::performance::UseNativeDefaults() = title;
	struct Owner {} root, other;
	struct Leaf
	{
		const Owner *Parent;
		bool Plain;
		bool Is_Plain_Mesh_Of(const Owner *owner) const { return Plain && Parent == owner; }
	} a{&root, true}, b{&root, true};
	struct Slot { Leaf *Model; };
	struct List
	{
		Slot Items[17] = {};
		int Length = 0;
		int Count() const { return Length; }
		const Slot &operator[](int i) const { return Items[i]; }
	} list;
	Epoch epoch;
	auto read = [&] { return epoch.Observe(&root, list); };
	result |= check(!read(), "empty LOD cannot publish a shadow generation");
	list.Length = 17;
	for (auto &item : list.Items) item.Model = &a;
	result |= check(!read(), "oversize shadow lists fall back");
	list.Length = 2;
	list.Items[1].Model = nullptr;
	result |= check(!read(), "missing shadow slot falls back");
	list.Items[1].Model = &b;
	b.Plain = false;
	result |= check(!read(), "derived meshes require the live shadow walk");
	b.Plain = true;
	b.Parent = &other;
	result |= check(!read(), "mismatched parent cannot certify future writes");
	b.Parent = &root;
	const auto first = read();
	result |= check(first && first == read(), "stable LOD publishes a nonzero generation");
	unsigned long long foreign = first;
	std::thread worker([&] { foreign = read(); });
	worker.join();
	result |= check(!foreign && first == read(), "foreign shadow reads fail closed");

	Matrix3D world(true);
	const Matrix3D identity(true);
	bool isIdentity = true;
	unsigned long bits = 0x2600;
	auto write = [&](const Matrix3D &matrix, bool visible) {
		WriteMeshTransform(matrix, visible, world, isIdentity, bits, 0x2000, 0x400, &epoch);
	};
	{
		Epoch::Mutation outer(epoch, false);
		{
			Epoch::Mutation inner(epoch, false);
			write(identity, true);
			result |= check(!read(), "nested publication cannot certify a partial hierarchy");
		}
		result |= check(!read(), "inner return cannot expose an outer edit");
	}
	result |= check(first == read() && !(bits & 0x2000), "equal writes preserve the token and clear bounds");
	for (int i = 0; i < 12; ++i) {
		const auto before = read();
		Matrix3D changed = identity;
		unsigned value;
		memcpy(&value, &changed[i / 4][i % 4], sizeof(value));
		value ^= i == 1 ? 0x80000000u : 1u;
		memcpy(&changed[i / 4][i % 4], &value, sizeof(value));
		{
			Epoch::Mutation publish(epoch, false);
			write(changed, true);
			write(identity, true); // Same leaf attached to another bone.
		}
		result |= check(read() && read() != before, "single-bit changes including signed zero revoke prior proof");
	}
	const auto visible = read();
	write(identity, false);
	const auto hidden = read();
	result |= check(hidden && hidden != visible, "animation visibility alone invalidates the caster");
	epoch.OnHiddenWrite(false, false);
	result |= check(read() == hidden, "repeating ordinary visibility preserves the generation");
	epoch.OnHiddenWrite(false, true);
	const auto both = read();
	result |= check(both && both != hidden, "ordinary hidden bit changes count even while animation-hidden");
	epoch.Invalidate(Epoch::External);
	const auto moved = read();
	result |= check(moved && moved != both, "external child setters invalidate the owner");
	{
		Epoch::Mutation animation(epoch, false);
		{
			Epoch::Mutation rebuild(epoch, true);
			list.Length = 3;
			result |= check(!read(), "LOD replacement cannot publish inside a callback");
		}
		result |= check(!read(), "nested rebuild leaves outer publication closed");
	}
	const auto grown = read();
	result |= check(grown && grown != moved, "previously absent slots revoke old generations");
	epoch.~Epoch();
	new (&epoch) Epoch();
	result |= check(read() && read() != grown, "recycled root storage cannot inherit a generation");

	// Exercise both policies regardless of the process switches.
	write(identity, true);
	epoch.Invalidate(Epoch::Binding);
	const auto ordinary = epoch.Observe(&root, list, false);
	epoch.Invalidate(Epoch::World);
	result |= check(!epoch.Published() && !Epoch::SameBinding(ordinary, ordinary),
		"ordinary generations never grant a binding-only proof");
	auto retained = [&] { return epoch.Observe(&root, list, true); };
	const auto bound = retained();
	Matrix3D shift(identity);
	shift[0].W = 31;
	{
		Epoch::Mutation publish(epoch, false);
		write(shift, true);
		write(identity, true);
		result |= check(epoch.WorldPending() && !retained(), "dirty pose stays private during animation");
	}
	const auto restored = retained();
	result |= check(restored != bound && retained() == restored && Epoch::SameBinding(bound, restored) &&
		!Epoch::SameBinding(ordinary, restored) && !Epoch::SameBinding(restored, 0),
		"returning to the old world retains only plain membership and visibility");
	write(shift, true);
	std::thread probe([&] { foreign = retained(); });
	probe.join();
	result |= check(!foreign && epoch.WorldPending(), "foreign probe cannot publish a pending pose");
	write(identity, false);
	const auto animHidden = retained();
	result |= check(animHidden && !Epoch::SameBinding(restored, animHidden),
		"animation visibility after world variation revokes the binding");
	write(shift, false);
	epoch.OnHiddenWrite(false, true);
	const auto userHidden = retained();
	result |= check(userHidden && !Epoch::SameBinding(animHidden, userHidden),
		"ordinary hidden edits revoke a dirty binding too");
	write(identity, false);
	epoch.Invalidate(Epoch::External);
	const auto external = retained();
	result |= check(external && !Epoch::SameBinding(userHidden, external), "external edits revoke a dirty binding");
	write(shift, false);
	{
		Epoch::Mutation outer(epoch, false);
		{
			Epoch::Mutation rebind(epoch, true);
			b.Parent = &other;
		}
		result |= check(!retained(), "nested replacement keeps the outer edit closed");
	}
	result |= check(!retained(), "lost parent prevents publication after a world edit");
	b.Parent = &root;
	const auto rebound = retained();
	result |= check(rebound && !Epoch::SameBinding(external, rebound), "same-address rebind needs a new range");
	// 15 version bits plus a private dirty bit. The next pose must
	// allocate a new binding range instead of aliasing the first one.
	for (unsigned i = 0; i < 32768; ++i) {
		epoch.Invalidate(Epoch::World);
		const auto pose = retained();
		result |= check(pose && pose != rebound && Epoch::SameBinding(rebound, pose) == (i != 32767),
			"pose serial rollover cannot revive an earlier token");
		if (result) break;
	}
	return result;
}

int hierarchyPublicationParity()
{
	using namespace rts::animation;
	struct Tree
	{
		unsigned long long Pose = 1;
		unsigned long long Previous = 0;
		unsigned long long Changed = ~0ull;
		unsigned long long Pose_Changes_Since(unsigned long long previous) const
		{
			return previous == Previous ? Changed : ~0ull;
		}
		Matrix3D Transform[3];
		bool Show[3] = {true, false, true};
		unsigned long long Skin_Pose_Id() const { return Pose; }
		const Matrix3D &Get_Transform(int bone) const { return Transform[bone]; }
		bool Get_Visibility(int bone) const { return Show[bone]; }
	};
	struct Parent
	{
		MeshPublication PublishedMeshes;
		bool MeshBoundsRefreshed = false;
	};
	struct Leaf
	{
		Parent *Container = nullptr;
		struct Attachment
		{
			bool Plain = true;
			mutable int Reads = 0;
			operator bool() const { ++Reads; return Plain; }
		} AttachedPlainMesh;
		Matrix3D Transform;
		bool IsTransformIdentity = false;
		unsigned long Bits = 0x802000;
		int Writes = 0;
		int Callbacks = 0;
		int BoundsCleared = 0;
		Tree **Active = nullptr;
		Tree *Replacement = nullptr;
		std::function<void()> Edit;
		void Invalidate_Cached_Bounding_Volumes() { ++BoundsCleared; Bits &= ~0x2000ul; }
		void Set_Mesh_Bone_Transform(const Matrix3D &source, bool show)
		{
			++Writes;
			WriteMeshTransform(source, show, Transform, IsTransformIdentity, Bits, 0x2000, 0x400);
		}
		void Set_Transform(const Matrix3D &source)
		{
			Transform = source;
			if (Active) *Active = Replacement;
			if (Edit) Edit();
		}
		void Set_Animation_Hidden(bool hide)
		{
			Bits = (Bits & ~0x400ul) | (hide ? 0 : 0x400);
		}
		void Update_Sub_Object_Transforms() { ++Callbacks; }
	};
	struct Node { Leaf *Model; int BoneIndex; };
	struct List
	{
		Node Child;
		int Size;
		mutable int Visits = 0;
		mutable int Probes = 0;
		int Count() const { ++Visits; return Size; }
		Node &operator[](int) { return Child; }
		const Node &operator[](int) const { ++Probes; return Child; }
	};
	Parent owner, other;
	Tree base, changed;
	Tree *tree = &base;
	for (int i = 0; i < 3; ++i) {
		base.Transform[i].Make_Identity();
		base.Transform[i][0][3] = static_cast<float>(i);
		changed.Transform[i] = base.Transform[i];
		changed.Transform[i][0][3] += 10;
	}
	changed.Pose = 2;
	changed.Show[1] = true;
	Leaf a, b, extra;
	a.Container = b.Container = extra.Container = &owner;
	List arrays[] = {{{&a, 0}, 1}, {{&b, 1}, 1}};
	List *lods = arrays;
	List additional = {{&extra, 2}, 0};
	int lodCount = 2;
	auto &published = owner.PublishedMeshes;
	auto update = [&] { published.Update(&owner, tree, lodCount, lods, additional); };
	auto prefetch = [&] { published.PrefetchLeaves(lodCount, lods, additional); };
	prefetch();
	int result = shadowCasterEpochParity();
	result |= check(!arrays[0].Visits && !additional.Visits, "no hints before first publication");
	update();
	update();
	const int priorReads = a.AttachedPlainMesh.Reads;
	prefetch();
	result |= check(arrays[0].Probes == 1 && arrays[1].Probes == 1 && !additional.Probes &&
		!a.Callbacks && !b.Callbacks && !a.BoundsCleared && !b.BoundsCleared &&
		priorReads == a.AttachedPlainMesh.Reads && !memcmp(&a.Transform, &base.Transform[0], sizeof(Matrix3D)),
		"leaf hints use only the live array and do not dispatch or modify attachments");
	result |= check(a.Writes == 1 && b.Writes == 1 && !extra.Writes && a.IsTransformIdentity &&
		!b.IsTransformIdentity && a.Bits == 0x800400 && b.Bits == 0x800000,
		"exact repeated pose skips writes across all mesh LODs");
	List large[] = {{{&a, 0}, 5}, {{&b, 1}, 5}};
	published.PrefetchLeaves(2, large, additional);
	result |= check(large[0].Probes == 5 && large[1].Probes == 1,
		"leaf hint budget spans all lists together");

	// A notification before insertion can have published the smaller group.
	additional.Size = 1;
	published.Invalidate();
	prefetch();
	result |= check(arrays[0].Probes == 1 && !additional.Probes, "no hints after structural invalidation");
	update();
	update();
	result |= check(extra.Writes == 1 && extra.Transform[0][3] == 2 && a.Writes == 2,
		"post-insertion invalidation includes the new attachment on the same pose");
	a.Bits |= 0x2000;
	extra.Bits |= 0x2000;
	owner.MeshBoundsRefreshed = true;
	update();
	update();
	result |= check(a.Writes == 2 && extra.Writes == 1 && a.BoundsCleared == 1 &&
		extra.BoundsCleared == 1 && a.Bits == 0x800400 && extra.Bits == 0x800400,
		"culling refresh causes exactly one bounds-only pass across LOD and additional models");
	for (int edit = 1; edit <= 2; ++edit) {
		if (edit == 1) a.Bits &= ~0x400ul;
		if (edit == 2) { a.Transform[0][3] = -0.0f; a.IsTransformIdentity = false; }
		published.Invalidate();
		update();
		update();
		result |= check(a.Writes == edit + 2 && a.Bits == 0x800400 && a.IsTransformIdentity &&
			!memcmp(&a.Transform, &base.Transform[0], sizeof(Matrix3D)),
			"independent visibility and position edits require republication");
	}
	auto reads = [&] {
		return a.AttachedPlainMesh.Reads + b.AttachedPlainMesh.Reads + extra.AttachedPlainMesh.Reads;
	};
	const int checked = reads();
	prefetch();
	tree = &changed;
	update();
	result |= check(checked > 0 && checked == reads() && a.Transform[0][3] == 10 &&
		b.Bits == 0x800400 && extra.Transform[0][3] == 12,
		"a full pose replacement reuses ownership and writes every LOD and additional model");
	changed.Previous = 2;
	changed.Pose = 3;
	changed.Changed = 1ull << 2;
	changed.Transform[2][0][3] = 27;
	changed.Show[2] = false;
	const int priorWrites = a.Writes;
	const int priorBounds = a.BoundsCleared;
	a.Bits |= 0x2000;
	owner.MeshBoundsRefreshed = true;
	update();
	update();
	result |= check(a.Writes == priorWrites && a.BoundsCleared == priorBounds + 1 &&
		a.Bits == 0x800400 && extra.Transform[0][3] == 27 && extra.Bits == 0x800000,
		"partial pose publishes only the changed attachment and clears refreshed bounds");

	// Bind a second time on a different bone. A change to the earlier
	// binding must never overwrite the later, unchanged one.
	additional.Child.Model = &a;
	published.Invalidate();
	update();
	changed.Previous = 3;
	changed.Pose = 4;
	changed.Changed = 1;
	changed.Transform[0][0][3] = -72;
	update();
	result |= check(a.Transform[0][3] == 27 && a.Bits == 0x800000,
		"duplicate mesh attachment preserves the last binding across partial publication");
	additional.Child.Model = &extra;
	published.Invalidate();
	changed.Transform[2][0][3] = 12;
	changed.Pose = 0;
	const int beforeUnpublished = extra.Writes;
	update();
	update();
	result |= check(extra.Writes == beforeUnpublished + 2, "unpublished poses never skip the hierarchy walk");
	tree = &base;
	extra.Container = &other;
	update();
	update();
	result |= check(extra.Callbacks == 2, "a foreign attachment prevents group reuse");

	extra.Container = &owner;
	b.AttachedPlainMesh.Plain = false;
	b.Active = &tree;
	b.Replacement = &changed;
	for (int i = 0; i < 2; ++i) {
		tree = &base;
		update();
		result |= check(b.Callbacks == i + 1 && b.Transform[0][3] == 1 &&
			(b.Bits & 0x400) && extra.Transform[0][3] == 12,
			"callbacks always run and can replace the tree before visibility and later children");
	}

	// A skinned mesh can be bound only to the root while many internal
	// bones animate. The public tree token still changes on each phase.
	tree = &base;
	base.Pose = 5;
	lodCount = 1;
	additional.Size = 0;
	published.Invalidate();
	update();
	const int visits = arrays[0].Visits, writes = a.Writes;
	base.Changed = AppliedTreePose::AllChildren;
	for (int i = 0; i < 3; ++i) {
		base.Previous = base.Pose++;
		base.Transform[2][0][3] += 1.0f;
		update();
	}
	result |= check(arrays[0].Visits == visits && a.Writes == writes,
		"unaffected root bindings skip the entire list across successive animated poses");
	owner.MeshBoundsRefreshed = true;
	a.Bits |= 0x2000;
	base.Previous = base.Pose++;
	update();
	result |= check(!owner.MeshBoundsRefreshed && !(a.Bits & 0x2000) && a.Writes == writes,
		"unchanged bindings still invalidate refreshed bounds on a new phase");
	base.Previous = base.Pose++;
	base.Changed = 1;
	base.Transform[0][0][3] = 17.0f;
	update();
	result |= check(a.Transform[0][3] == 17.0f && a.Writes == writes + 1,
		"all changed bindings take the ordered direct write path");
	additional.Size = 1;
	published.Invalidate();
	update();
	base.Previous = base.Pose++;
	base.Changed = AppliedTreePose::AllChildren;
	base.Transform[2][0][3] = -71;
	update();
	result |= check(extra.Transform[0][3] == -71 && a.Writes == writes + 2,
		"new non-root attachment rebuilds the complete published binding mask");
	// Reparenting revokes the proof even when the next pose is a full
	// replacement. A subsequent full update must still dispatch callbacks.
	published.Invalidate();
	extra.Container = &other;
	const int calls = extra.Callbacks;
	for (int i = 0; i < 2; ++i) {
		base.Pose += 2;
		base.Transform[2][0][3] += 1;
		update();
		result |= check(extra.Callbacks == calls + i + 1 && extra.Transform[0][3] == -70 + i,
			"a revoked ownership proof cannot survive a full pose change");
	}

	struct Bindings {
		Node Nodes[7]{};
		int Size = 0;
		mutable int Reads = 0;
		int Count() const { ++Reads; return Size; }
		const Node &operator[](int index) const { ++Reads; return Nodes[index]; }
	};
	static_assert(sizeof(PoseVisits<Leaf *>) <= 64, "bounded HLOD visit table");
	{
		const bool enabled = rts::render::MeshVisitEnabled();
		Parent model;
		Leaf children[16];
		for (auto &child : children) child.Container = &model;
		Bindings lists[2], linked;
		Bindings *live = lists;
		PoseVisits<Leaf *> visits;
		auto &publication = model.PublishedMeshes;
		const int levels = 2;
		for (int i = 0; i < 7; ++i) {
			lists[0].Nodes[i] = {children + i, 0};
			lists[1].Nodes[i] = {children + 7 + i, 2};
		}
		lists[0].Size = 7;
		visits.Prepare(levels, live, linked);
		result |= check(visits.Ready() == enabled && visits.Peek(0, 6) == (enabled ? children + 6 : nullptr),
			"overflow visits require explicit Zero Hour selection");
		visits.Invalidate();
		lists[1].Size = 7;
		linked.Size = 3;
		linked.Nodes[0] = {children + 14, 2};
		linked.Nodes[1] = {children, 1};
		linked.Nodes[2] = {children + 15, 0};
		visits.Prepare(levels, live, linked);
		result |= check(!visits.Ready(), "no partial publication beyond sixteen bindings");
		visits.Invalidate();
		linked.Size = 2;
		visits.Prepare(levels, live, linked);
		result |= check(visits.Ready() == enabled, "sixteen bindings include the additional list");
		Tree *current = &base;
		auto propagate = [&] { publication.Update(&model, current, levels, live, linked, &visits); };
		propagate();
		lists[0].Reads = lists[1].Reads = linked.Reads = 0;
		base.Pose += 2;
		propagate();
		base.Previous = base.Pose++;
		base.Changed = 1;
		propagate();
		model.MeshBoundsRefreshed = true;
		propagate();
		result |= check(children[0].Writes == 6 && children[0].BoundsCleared == 2 &&
			children[14].BoundsCleared == 1 && !model.MeshBoundsRefreshed &&
			!memcmp(&children[0].Transform, &base.Transform[1], sizeof(Matrix3D)) &&
			(!lists[0].Reads && !lists[1].Reads && !linked.Reads) == enabled,
			"full and partial updates preserve duplicate order and refresh all bounds");
		// A callback replaces a wide table with an inline table. The next
		// leaf is taken from the rebuilt list at its original list index.
		publication.Invalidate();
		children[0].AttachedPlainMesh.Plain = false;
		children[0].Edit = [&] {
			visits.Invalidate();
			lists[0].Size = 2;
			lists[0].Nodes[1] = {children + 15, 0};
			lists[1].Size = linked.Size = 0;
			visits.Prepare(levels, live, linked);
		};
		const int before = children[1].Writes;
		propagate();
		result |= check(children[0].Callbacks == 1 && children[1].Writes == before &&
			children[15].Writes == 1 && visits.Peek(0, 1) == children + 15,
			"callback replacement never reuses released overflow storage");
	}
	// First exercise ordinary traversal, then invalidation with and without
	// an immediate nested rebuild. An edit of an earlier list shifts the
	// flat index of the next additional model, but not its live list index.
	for (int variant = 0; variant < 3; ++variant) {
		Parent model;
		Leaf children[6];
		for (auto &child : children) child.Container = &model;
		Bindings original, replacement[2], linked;
		original.Nodes[0] = {children, 1};
		original.Nodes[1] = {children + 1, 0};
		original.Size = 2;
		replacement[0].Nodes[0] = {children + 1, 0};
		replacement[0].Nodes[1] = {children + 2, 2};
		replacement[0].Size = 2;
		replacement[1].Nodes[0] = {children + 3, 1};
		replacement[1].Size = 1;
		linked.Nodes[0] = {children + 4, 1};
		linked.Nodes[1] = {children + 1, 0};
		linked.Size = 2;
		Bindings *live = &original;
		int levels = 1;
		Tree *current = &base;
		PoseVisits<Leaf *> visits;
		visits.Prepare(levels, live, linked);
		auto &publication = model.PublishedMeshes;
		publication.PrefetchLeaves(visits);
		auto edit = [&] {
			visits.Invalidate();
			publication.Invalidate();
			if (variant == 2) visits.Prepare(levels, live, linked);
		};
		int sequence = 0;
		children[0].AttachedPlainMesh.Plain = false;
		children[0].Edit = [&] {
			sequence = sequence * 10 + 1;
			current = &changed;
			levels = 2;
			live = replacement;
			edit();
		};
		children[4].AttachedPlainMesh.Plain = false;
		children[4].Edit = [&] {
			sequence = sequence * 10 + 2;
			current = &base;
			replacement[0].Size = 1;
			linked.Nodes[1] = {children + 5, 0};
			edit();
		};
		result |= check(visits.Ready() && visits.Peek(0, 0) == children &&
			!visits.Peek(0, 2) && !visits.Peek(1, 0) && !sequence, "compact LOD lookup and hint isolation");
		publication.Update(&model, current, levels, live, linked, variant ? &visits : nullptr);
		result |= check(sequence == 12 && children[0].Callbacks == 1 && children[4].Callbacks == 1 &&
			children[1].Writes == 0 && children[2].Writes == 1 && children[3].Writes == 1 &&
			children[5].Writes == 1 && (children[0].Bits & 0x400) && !(children[4].Bits & 0x400) &&
			!memcmp(&children[0].Transform, &base.Transform[1], sizeof(Matrix3D)) &&
			!memcmp(&children[2].Transform, &changed.Transform[2], sizeof(Matrix3D)) &&
			!memcmp(&children[3].Transform, &changed.Transform[1], sizeof(Matrix3D)) &&
			!memcmp(&children[5].Transform, &base.Transform[0], sizeof(Matrix3D)),
			"callbacks rebind the live hierarchy, visibility and LOD arrays without repeating an index");

		linked.Size = 0;
		live[0].Nodes[0] = {children + 3, 0}; // duplicate, last binding wins
		visits.Invalidate();
		publication.Invalidate();
		visits.Prepare(levels, live, linked);
		live[0].Reads = live[1].Reads = linked.Reads = 0;
		publication.Update(&model, current, levels, live, linked, &visits);
		model.MeshBoundsRefreshed = true;
		children[3].Bits |= 0x2000;
		publication.Update(&model, current, levels, live, linked, &visits);
		result |= check(!live[0].Reads && !live[1].Reads && !linked.Reads &&
			visits.Peek(1, 0) == children + 3 && children[3].Writes == 3 &&
			!(children[3].Bits & 0x2000) && !model.MeshBoundsRefreshed &&
			!memcmp(&children[3].Transform, &current->Transform[1], sizeof(Matrix3D)),
			"stable visits avoid array reads and retain duplicate order and bounds invalidation");
		base.Previous = base.Pose++;
		base.Changed = 1;
		base.Transform[0][0][3] += 2;
		publication.Update(&model, current, levels, live, linked, &visits);
		result |= check(children[3].Writes == 5 && !live[0].Reads && !live[1].Reads &&
			!memcmp(&children[3].Transform, &current->Transform[1], sizeof(Matrix3D)),
			"partial change of an earlier duplicate still republishes the final binding");
		visits.Invalidate();
		live[0].Nodes[0].Model = nullptr;
		visits.Prepare(levels, live, linked);
		result |= check(!visits.Ready(), "detaching children are never published");
		visits.Invalidate();
		live[0].Nodes[0].Model = children + 3;
		live[0].Size = 17;
		visits.Prepare(levels, live, linked);
		result |= check(!visits.Ready() && !visits.Peek(0, 0), "oversize hierarchy has no partial view");
		for (int bone : {-1, 256}) {
			visits.Invalidate();
			live[0].Size = 1;
			live[0].Nodes[0].BoneIndex = bone;
			visits.Prepare(levels, live, linked);
			result |= check(!visits.Ready(), "unexpected bone indices never alias compact bindings");
		}
	}
	return result;
}

struct TestRawClip
{
	int Reads = 0;
	float Offset = 0;
	void Get_Translation(Vector3 &v, int i, float frame)
	{
		++Reads;
		v.Set(Offset + frame, i * -0.01343f, -0.0f);
	}
	void Get_Orientation(Quaternion &q, int i, float frame)
	{
		++Reads;
		q.Set(0.03f * (i % 5), 0.02f * frame, -0.17f, 0.97f);
	}
	bool Get_Visibility(int i, float) { ++Reads; return (i % 3) != 0; }
};

struct KeyChannel
{
	int Reads = 0;
	float Offset = 0;
	void Get_Vector(int frame, float *value)
	{
		++Reads;
		*value = frame == 2 ? -0.0f : frame * 0.0317f + Offset;
	}
	void Get_Vector_As_Quat(int frame, Quaternion &value)
	{
		++Reads;
		if (frame % 3 == 0) value.Set();
		else if (frame % 3 == 1) value.Set(0.0f, 0.0f, 0.6f, 0.8f);
		else value.Set(0.0f, 0.0f, -0.8f, -0.6f);
	}
	int Get_Bit(int frame) { ++Reads; return frame % 2; }
};

struct KeyNode
{
	KeyChannel *X, *Y, *Z, *Q, *Vis;
};

int rawArcParity()
{
	using namespace rts::animation;
	const unsigned saved = _mm_getcsr();
	const unsigned controls = (saved | _MM_MASK_MASK) & ~(_MM_ROUND_MASK | _MM_EXCEPT_MASK);
	_mm_setcsr(controls);
	WWMath::Init();
	int result = 0;
	RawFrameKey a[64], b[64];
	for (int i = 1; i < 64; ++i) {
		const float angle = i * 0.0473f;
		a[i].Orientation.Set(0.0f, sinf(angle), 0.0f, cosf(angle));
		b[i].Orientation.Set(sinf(0.59f * angle), 0.0f, -0.0f, cosf(0.59f * angle));
	}
	// Cover identity, antipodes, the nearest non-linear angle, a right
	// angle, and both sides of Fast_Acos's table/CRT boundary.
	for (int i = 1; i <= 7; ++i) a[i].Orientation.Set(-0.0f, 0.0f, 0.0f, 1.0f);
	b[1].Orientation.Set();
	b[2].Orientation.Set(-0.0f, 0.0f, 0.0f, -1.0f);
	b[3].Orientation.Set(0.000345267f, 0.0f, 0.0f, 0.99999994f);
	b[4].Orientation.Set(0.0f, 1.0f, 0.0f, 0.0f);
	b[5].Orientation.Set(0.0f, 0.0f, 0.2222f, 0.975f);
	b[6].Orientation.Set(0.0f, 0.0f, 0.2222f, 0.9750001f);
	b[7].Orientation.Set(0.0f, 0.0f, 0.2222f, -0.9749999f);

	const unsigned long long id = NextPoseId();
	for (unsigned rounding : {_MM_ROUND_NEAREST, _MM_ROUND_DOWN, _MM_ROUND_UP, _MM_ROUND_TOWARD_ZERO}) {
		const unsigned mode = controls | rounding;
		_mm_setcsr(mode);
		for (int step = 0; step < 6; ++step) {
			// Grow a partial entry, hit it with another extent, then force a
			// collision with a different interval and revisit the first.
			const int count = step == 0 ? 8 : step == 2 ? 33 : 64;
			const int first = step == 3 ? 65 : 1;
			const RawFrameKey *left = step == 3 ? b : a;
			const RawFrameKey *right = step == 3 ? a : b;
			const RawRotationArc *arcs = RawIntervalArcs(id, mode, count, first, first+1, left, right);
			for (int i = 1; i < count; ++i) {
				for (float ratio : {0.00000011920929f, 0.0625f, 0.173f, 0.5f, 0.98713f, 0.99999994f}) {
					Quaternion reference, actual;
					Fast_Slerp(reference, left[i].Orientation, right[i].Orientation, ratio);
					arcs[i].Sample(actual, left[i].Orientation, right[i].Orientation, ratio);
					if (memcmp(&reference, &actual, sizeof(reference)) != 0) {
						fprintf(stderr, "arc mismatch control=%u step=%d bone=%d phase=%.9g\n",
							rounding, step, i, ratio);
						result |= check(false, "cached interpolation matches Fast_Slerp bytes");
						break;
					}
				}
			}
		}
	}
	_mm_setcsr(controls);
	const auto collision = NextPoseId();
	const RawRotationArc *resident[4];
	for (int i = 0; i < 4; ++i) {
		const int first = i * 64;
		resident[i] = RawIntervalArcs(collision, controls, 64, first, first + 1, a, b);
		for (int j = 0; j < i; ++j)
			result |= check(resident[j] != resident[i], "colliding intervals use distinct cache ways");
	}
	for (int i = 0; i < 4; ++i) {
		const int first = i * 64;
		result |= check(resident[i] == RawIntervalArcs(collision, controls, 5, first, first + 1, a, b),
			"a smaller rig can read the exact interval prefix");
	}
	const auto *wrap = RawIntervalArcs(collision, controls, 64, 64, 0, a, a);
	result |= check(wrap != resident[1] && wrap[4].Linear && !resident[1][4].Linear,
		"changing only the second endpoint selects a distinct rotation arc");
	WWMath::Shutdown();
	_mm_setcsr(saved);
	return result;
}

int packedPoseKeyParity()
{
	using namespace rts::animation;
	const unsigned saved = _mm_getcsr();
	constexpr unsigned daz = 0x40u;
	constexpr unsigned ftz = _MM_FLUSH_ZERO_MASK;
	const unsigned controls = (saved | _MM_MASK_MASK) & ~(_MM_ROUND_MASK | _MM_EXCEPT_MASK | ftz | daz);
	_mm_setcsr(controls);
	WWMath::Init();
	int result = 0;
#if !defined(_M_ARM64EC)
	result |= check(bool(PoseLaneCounters::Current()) == nativeSettingExpected("RTS_POSE_LANES"),
		"pose lanes respect the title default and explicit overrides");
#endif
	RawFrameKey left[64], right[64];
	RawRotationArc arcs[64] = {};
	RawPoseSample actual[64], reference[64];
	for (int i = 1; i < 64; ++i) {
		const float angle = 0.067f * i;
		const float a = sinf(angle) * 0.5f;
		left[i].Orientation.Set(a, -a, a, cosf(angle));
		right[i].Orientation.Set(cosf(angle), a, a, -a);
		left[i].Translation.Set(-0.0f, 0.057f * i, i - 17.0f);
		right[i].Translation.Set(0.0f, 29.0f - i, -0.25f * i);
		left[i].Translated = right[i].Translated = (i % 5 != 0);
		left[i].Visible = (i % 3 != 0);
		right[i].Visible = !left[i].Visible;
	}
	left[1].Orientation.Set();
	right[1].Orientation.Set();
	left[2].Orientation.Set(-0.0f, 0.5f, 0.0f, 0.8660254f);
	right[2].Orientation.Set(0.0f, -0.5f, -0.0f, -0.8660254f);
	left[3].Orientation.Set(0.5f, -0.5f, 0.5f, 0.5f);
	right[3].Orientation.Set(0.5f, -0.5f, -0.5f, -0.5f);
	const float tiny = std::bit_cast<float>(0x00800001u);
	left[4].Orientation.Set(tiny, -0.0f, tiny, 1.0f);
	right[4].Orientation.Set(-tiny, tiny, 0.0f, 1.0f);
	auto equal = [](const RawPoseSample &x, const RawPoseSample &y) {
		return x.Visible == y.Visible && !memcmp(&x.Translation, &y.Translation, sizeof(Vector3)) &&
			!memcmp(&x.Rotation, &y.Rotation, sizeof(Matrix3D));
	};
	for (unsigned rounding : {_MM_ROUND_NEAREST, _MM_ROUND_DOWN, _MM_ROUND_UP, _MM_ROUND_TOWARD_ZERO}) {
		for (unsigned flush : {0u, daz, ftz, ftz | daz}) {
			_mm_setcsr(controls | rounding | flush);
			for (int i = 1; i < 64; ++i) arcs[i].Prepare(left[i].Orientation, right[i].Orientation);
			for (float ratio : {0.00000011920929f, 0.25f, 0.403f, 0.5f, 0.99999994f}) {
				for (int i = 1; i < 63; i += 2) {
					__m128 first, second;
					const bool accepted = TryPosePair(left+i, right+i, arcs+i, ratio, first, second);
					result |= check(accepted == (arcs[i].Linear == arcs[i+1].Linear),
						"mixed interpolation pairs take the ordinary path");
					if (!accepted) continue;
					const auto x = InterpolatePoseKey(left[i], right[i], arcs[i], ratio);
					const auto y = InterpolatePoseKey(left[i+1], right[i+1], arcs[i+1], ratio);
					result |= check(!memcmp(&x, &first, sizeof(x)) && !memcmp(&y, &second, sizeof(y)),
						"paired quaternions match individual weight evaluation bitwise");
				}
				const int tail = SamplePackedKeys(left, right, arcs, ratio, 64, actual);
				result |= check(tail == 61, "four-lane pose sampler covers every complete block");
				for (int i = 1; i < tail; ++i) {
					Quaternion q;
					Fast_Slerp(q, left[i].Orientation, right[i].Orientation, ratio);
					Build_Matrix3D(q, reference[i].Rotation);
					reference[i].Visible = left[i].Visible;
					if (left[i].Translated)
						Vector3::Lerp(left[i].Translation, right[i].Translation, ratio, &reference[i].Translation);
					else reference[i].Translation = left[i].Translation;
					if (!equal(actual[i], reference[i])) {
						fprintf(stderr, "packed key mismatch rounding=%u flush=%u ratio=%.9g pivot=%d\n",
							rounding, flush, ratio, i);
						result |= check(false, "packed pose matches direct slerp and matrix bits");
						break;
					}
				}
			}
		}
	}
	_mm_setcsr(controls);
	const __m128 identity = _mm_setr_ps(0, 0, 0, 1);
	for (float angle : {-1.0f, 16.0f, std::bit_cast<float>(0x7fc00123u)}) {
		const RawRotationArc bad[2] = {{1.0f, 1.0f, false, false}, {angle, 1.0f, false, false}};
		__m128 first = identity, second = identity;
		result |= check(!TryPosePair(left+1, right+1, bad, 0.5f, first, second) &&
			!memcmp(&first, &identity, sizeof(first)) && !memcmp(&second, &identity, sizeof(second)),
			"exceptional angles decline before table access and leave both destinations unchanged");
	}
	if (auto *lanes = PoseLaneCounters::Current())
		result |= check(lanes->Linear && lanes->Spherical && lanes->Pairs > lanes->Linear + lanes->Spherical,
			"the live sampler exercised linear, spherical and fallback pairs");
	for (unsigned bits : {0x7fc00123u, 0xff800000u, 0x40800001u}) {
		const __m128 bad = _mm_setr_ps(0, std::bit_cast<float>(bits), 0, 1);
		result |= check(!BuildPoseRotations(identity, identity, bad, identity, actual),
			"exceptional quaternion returns the whole block to ordinary evaluation");
	}
	left[7].Orientation.Set(8.0f, 0.0f, 0.0f, 0.0f);
	right[7].Orientation = left[7].Orientation;
	for (int i = 1; i <= 12; ++i) {
		arcs[i].Prepare(left[i].Orientation, right[i].Orientation);
		actual[i].Rotation[0].W = 37.0f;
	}
	const int retry = SamplePackedKeys(left, right, arcs, 0.5f, 13, actual);
	result |= check(retry == 5 && actual[4].Rotation[0].W == 0.0f &&
		actual[5].Rotation[0].W == 37.0f && actual[12].Rotation[0].W == 37.0f,
		"an unusual second group leaves that group and all following samples untouched for scalar retry");
	KeyChannel channel;
	KeyNode nodes[64] = {};
	for (int i = 1; i < 64; ++i)
		nodes[i] = {&channel, nullptr, nullptr, i % 3 ? &channel : nullptr, i % 2 ? &channel : nullptr};
	const auto id = NextPoseId();
	for (int count : {2, 4, 5, 6, 7, 8, 16, 19, 32, 35, 63, 64}) {
		for (float phase : {0.0f, 0.125f, 1.0f, 2.125f, 2.875f}) {
			SampleRawKeys(nodes, id, controls, count, 3, phase, reference);
			SampleRawKeys(nodes, id, controls, count, 3, phase, actual, nullptr, true);
			for (int i = 1; i < count; ++i)
				result |= check(equal(actual[i], reference[i]),
					"packed keys retain sparse channels, exact endpoints, wrapping and scalar tails");
		}
	}
	// The raw sampler must decline before arithmetic for every combination
	// with even one exception unmasked.
	TestRawClip fallback;
	RawPoseSource source;
	source.Loaded();
	bool declined = true;
	for (unsigned mask = 0; mask < _MM_MASK_MASK; mask += _MM_MASK_INVALID) {
		_mm_setcsr((controls & ~_MM_MASK_MASK) | mask);
		declined &= !SampleRawPose(fallback, source, 5, 0.5f, nodes, 3);
	}
	_mm_setcsr(controls);
	result |= check(declined && !fallback.Reads, "all unmasked modes bypass raw sampling");
	WWMath::Shutdown();
	_mm_setcsr(saved);
	return result;
}

#if defined(RTS_HAS_POSE_WIDE)
int wideGroupsParity(rts::animation::WidePoseSampler wide)
{
	using namespace rts::animation;
	int result = 0;
	const unsigned mode = _MM_MASK_MASK;
	RawFrameKey a[16], b[16];
	RawRotationArc arcs[16];
	PackedRotationInterval groups[4];
	RawPoseSample live[18], expected[16];
	for (auto &bone : live) {
		bone.Rotation = Matrix3D(true);
		bone.Rotation[0].W = -43.0f;
		bone.Translation.Set(-1.0f, 2.0f, 3.0f);
		bone.Visible = true;
	}
	for (int mask = 0; mask < 256; ++mask) {
		// Cover all 256 masks, including the two orientations of a
		// completely linear group adjacent to a spherical group.
		for (int i = 0; i < 16; ++i) {
			const float angle = 0.177f * (i + 1);
			a[i].Orientation.Set(-0.0f, 0.0f, 0.0f, 1.0f);
			if (mask & (1 << i)) b[i].Orientation.Set(0.0f, -0.0f, 0.0f, i % 2 ? -1.0f : 1.0f);
			else b[i].Orientation.Set(sinf(angle), 0.0f, -0.0f, cosf(angle));
			arcs[i].Prepare(a[i].Orientation, b[i].Orientation);
		}
		for (int i = 0; i < 16; i += 4)
			if (!groups[i / 4].Prepare(a + i, b + i, arcs + i))
				return check(false, "ordinary wide groups must be admissible");
		for (float ratio : {std::bit_cast<float>(0x00800000u), 0.125f, 0.417f, 0.99999994f}) {
			_mm_setcsr(mode | _MM_EXCEPT_DIV_ZERO);
			for (int i = 0; i < 16; i += 4)
				if (!groups[i / 4].Sample(ratio, expected + i))
					return check(false, "four-bone oracle must succeed");
			const auto status = _mm_getcsr();
			_mm_setcsr(mode | _MM_EXCEPT_DIV_ZERO);
			const bool ok = wide(groups, 2, ratio, live + 1);
			result |= check(ok && status == _mm_getcsr(), "wide rotations preserve every MXCSR flag");
			if (!ok) return result;
			for (int i = 0; i < 16; ++i)
				if (memcmp(&live[i + 1].Rotation, &expected[i].Rotation, sizeof(Matrix3D)) ||
					!live[i + 1].Visible || live[i + 1].Translation.X != -1.0f)
					return check(false, "all wide rotation lanes match the paired four-bone groups");
		}
	}
	result |= check(live[0].Rotation[0].W == -43.0f && live[17].Rotation[0].W == -43.0f,
		"wide rotation stores stay inside the admitted range");
	for (unsigned controls : {mode | _MM_ROUND_UP, mode | _MM_FLUSH_ZERO_MASK, mode | 0x40u,
			mode & ~_MM_MASK_INVALID}) {
		_mm_setcsr(controls);
		result |= check(!wide(groups, 2, 0.375f, live) && _mm_getcsr() == controls,
			"nonordinary controls bypass AVX interpolation");
	}
	_mm_setcsr(mode | _MM_EXCEPT_DIV_ZERO);
	for (float ratio : {0.0f, 1.0f, std::bit_cast<float>(1u), std::bit_cast<float>(0x7fc00001u)})
		result |= check(!wide(groups, 2, ratio, live), "unusual wide phase rejected");
	// The first block can already have raised flags when the later one
	// rejects. No speculative exception may survive into ordinary retry.
	groups[3].Theta = _mm_set1_ps(std::bit_cast<float>(0x7fc00001u));
	_mm_setcsr(mode | _MM_EXCEPT_DIV_ZERO);
	result |= check(!wide(groups, 2, 0.417f, live + 1) && _mm_getcsr() == (mode | _MM_EXCEPT_DIV_ZERO),
		"a rejected second block restores incoming status before fallback");
	return result;
}

int wideIntervalParity(rts::animation::WidePoseSampler wide)
{
	using namespace rts::animation;
	auto *stream = RawAnimationStream::Current();
	if (!stream || !PoseIntervalStream::Current()) return check(false, "pose wide needs both live caches");
	const unsigned mode = _MM_MASK_MASK;
	KeyChannel channel;
	KeyNode nodes[64] = {};
	for (int i = 1; i < 64; ++i) {
		if (i % 4) nodes[i].Q = &channel;
		if (i % 2) nodes[i].Vis = &channel;
		if (i % 7 == 0) nodes[i].X = nodes[i].Y = &channel;
		if (i % 8 == 3) nodes[i].Z = &channel;
	}
	RawPoseSource source;
	source.Loaded();
	TestRawClip clip;
	RawPoseSample expected[64];
	int result = 0;
	static unsigned calls;
	const WidePoseSampler observe = [](const PackedRotationInterval *groups, int blocks, float t,
			RawPoseSample *out) {
		++calls;
		return SamplePoseWideAVX2(groups, blocks, t, out);
	};
	for (int count : {8, 9, 10, 11, 12, 13, 16, 17, 32, 63, 64}) {
		for (float phase : {1.375f, 2.875f}) {
			// Ordinary sampling warms an interval, but not a phase slot.
			_mm_setcsr(mode);
			SampleRawKeys(nodes, source.Id(), mode, count, 3, phase, expected, stream, true);
			_mm_setcsr(mode | _MM_EXCEPT_DIV_ZERO);
			SampleRawKeys(nodes, source.Id(), mode, count, 3, phase, expected, stream, true);
			const auto status = _mm_getcsr();
			const int reads = channel.Reads;
			calls = 0;
			_mm_setcsr(mode | _MM_EXCEPT_DIV_ZERO);
			const auto *out = SampleRawPose(clip, source, count, phase, nodes, 3, wide ? observe : nullptr);
			result |= check(out && _mm_getcsr() == status && channel.Reads == reads &&
				calls == unsigned(wide && count >= 9), "warm interval dispatch, channel reads and status");
			if (!out) return result;
			for (int i = 1; i < count; ++i)
				if (memcmp(&out[i].Rotation, &expected[i].Rotation, sizeof(Matrix3D)) ||
					memcmp(&out[i].Translation, &expected[i].Translation, sizeof(Vector3)) ||
					out[i].Visible != expected[i].Visible)
					return check(false, "wide prefix, ordinary group and scalar tail retain all channel bits");
			const auto before = calls;
			result |= check(out == SampleRawPose(clip, source, count, phase, nodes, 3, wide ? observe : nullptr) &&
				calls == before, "exact phase hit never replays a wide prefix");
		}
	}
	// Force a decline after a write to the private slot. Both the current
	// request and the next exact cache hit must see ordinary output.
	const WidePoseSampler reject = [](const PackedRotationInterval *, int, float, RawPoseSample *out) {
		++calls;
		out[0].Rotation[0].W = 47.0f;
		return false;
	};
	calls = 0;
	const auto *retried = SampleRawPose(clip, source, 64, 1.25f, nodes, 3, reject);
	result |= check(retried && retried[1].Rotation[0].W == 0.0f &&
		retried == SampleRawPose(clip, source, 64, 1.25f, nodes, 3, reject) && calls == 1,
		"an unpublished wide prefix is overwritten before the ordinary result is cached");
	struct Reader final : RawPoseReader {
		int reads = 0;
		bool Read(unsigned long long, unsigned, int, float, bool, RawPoseSample *) override
		{
			++reads;
			return false;
		}
	} reader;
	calls = 0;
	auto *previous = RawPoseReader::Active;
	RawPoseReader::Active = &reader;
	const auto *page = SampleRawPose(clip, source, 64, 1.125f, nodes, 3, wide ? observe : nullptr);
	RawPoseReader::Active = previous;
	result |= check(page && reader.reads == 1 && calls == 0, "active worker page retains its delivery boundary");
	source.Invalidate();
	result |= check(!SampleRawPose(clip, source, 64, 1.375f, nodes, 3, wide) && !clip.Reads,
		"an escaped channel prevents both exact and wide reuse");
	return result;
}

int wideWorldParity()
{
	using namespace rts::animation;
	constexpr unsigned mode = _MM_MASK_MASK;
	constexpr int count = 19, sampled = 17;
	RawPoseSample samples[sampled];
	int result = 0;
	for (int scenario = 0; scenario < 12; ++scenario) {
		_mm_setcsr(mode);
		const float scale = scenario == 6 ? -0.75f : 0.317f;
		const unsigned controls = scenario == 7 ? mode | _MM_FLUSH_ZERO_MASK : mode;
		const int limit = scenario == 8 ? 8 : sampled;
		const int capture = scenario == 1 ? 1 : scenario == 2 ? 7 : scenario == 3 ? 16 : 0;
		PivotClass expected[count], live[count];
		for (int i = 0; i < count; ++i) {
			const int parent = scenario == 9 && i == 3 ? 5 : i / 2;
			for (auto *tree : {expected, live}) {
				auto &p = tree[i];
				p.Parent = &tree[parent];
				p.BaseTransform[0].Set(0.87f, -0.17f, 0.3f, i * 0.15f);
				p.BaseTransform[1].Set(-0.09f, 1.08f, -0.2f, -0.0f);
				p.BaseTransform[2].Set(0.001f, 0.05f, -0.9031f, -1.717f);
				p.Transform.Set_Translation(Vector3(-0.0f, 17.0f, -21.5f));
				p.IsVisible = i % 2 == 0;
				p.IsCaptured = i && (i == capture || i == count - 1);
				p.WorldSpaceTranslation = scenario % 2 != 0;
				p.CapTransform.Set_Translation(Vector3(1.375f, -0.5f, 2.75f));
			}
			if (!i || i >= sampled) continue;
			auto &s = samples[i];
			s.Rotation = Matrix3D(true);
			s.Rotation[0].Set(-0.5f, 0.31f, 0.03f, 0.0f);
			s.Rotation[1].Set(0.7f, -0.0f, -0.19f, 0.0f);
			s.Rotation[2].Set(-0.0f, 0.07f, -0.5f, 0.0f);
			s.Visible = i % 3 == 0;
			s.Translation.Set(i == 4 ? std::bit_cast<float>(1u) : -0.0f, 0.0f, i % 2 ? 0.0f : i * 0.167f);
		}
		if (scenario == 11) {
			// A non-finite first declined row and a captured suffix both
			// go through the selected owner writer, including shared +0 rows.
			for (int i = 6; i < sampled; ++i)
				samples[i].Translation.Set(0.0f, 0.0f, 0.0f);
			samples[6].Rotation[1].Y = std::bit_cast<float>(0x7fc0ab83u);
			expected[9].IsCaptured = live[9].IsCaptured = true;
		}
		if (scenario == 4) samples[6].Rotation[0].X = std::bit_cast<float>(0x7fc00019u);
		if (scenario == 5) samples[6].Translation.Z = std::bit_cast<float>(0x7f800000u);
		if (scenario == 10) {
			// No other bone raises a flag in this exact signed-zero case.
			for (auto *tree : {expected, live}) {
				tree[0].Transform[0].Set(-1.0f, -1.0f, -1.0f, -0.0f);
				for (int i = 1; i < count; ++i) {
					tree[i].BaseTransform = Matrix3D(true);
					tree[i].IsCaptured = false;
				}
			}
			for (int i = 1; i < sampled; ++i) {
				samples[i].Rotation = Matrix3D(true);
				samples[i].Translation.Set(0.0f, 0.0f, 0.0f);
			}
		}
		_mm_setcsr(controls | _MM_EXCEPT_DIV_ZERO);
		ApplyRawPose(expected, count, scale, samples, limit);
		const auto status = _mm_getcsr();
		_mm_setcsr(controls | _MM_EXCEPT_DIV_ZERO);
		const auto applied = ApplyPoseWorld(live, count, scale, samples, limit);
		result |= check(_mm_getcsr() == status, "paired world rows and fallback preserve sticky flags");
		if (scenario == 10)
			result |= check(status == (mode | _MM_EXCEPT_DIV_ZERO) &&
				std::bit_cast<unsigned>(live[1].Transform[0].W) == 0x80000000u,
				"duplicated lanes preserve negative zero without introducing flags");
		const bool eligible = PoseWorldEnabled() && scenario != 6 && scenario != 7 && scenario != 8;
		const int first = capture ? capture : (scenario == 4 || scenario == 5 || scenario == 11 ? 6 : limit);
		result |= check(applied == (eligible ? first - 1 : 0), "world prefix stops before control or exceptional output");
		for (int i = 0; i < count; ++i)
			result |= check(live[i].IsVisible == expected[i].IsVisible &&
				!memcmp(&live[i].Transform, &expected[i].Transform, sizeof(Matrix3D)),
				"paired rows preserve live parent order, capture and unanimated visibility");
	}
	return result;
}

int widePoseParity()
{
	using namespace rts::animation;
	int result = check(!SelectWidePoseSampler() && !PoseWorldEnabled(), "wide paths require the title marker");
	struct CPU {
		int leaf = 7;
		int state = 7 << 26;
		int support = 1 << 5;
		unsigned long long xcr = 6;
		mutable int reads = 0;
		void Query(int n, int *words) const
		{
			if (!n) words[0] = leaf;
			else if (n == 1) words[2] = state;
			else words[1] = support;
		}
		unsigned long long XState() const { ++reads; return xcr; }
	};
	CPU cpu;
	result |= check(PoseWideSupported(cpu) && cpu.reads == 1, "AVX2 requires both vector register files");
	cpu.leaf = 6;
	result |= check(!PoseWideSupported(cpu) && cpu.reads == 1, "missing extended features decline before XGETBV");
	for (int bit : {26, 27, 28}) {
		cpu = CPU{};
		cpu.state &= ~(1 << bit);
		result |= check(!PoseWideSupported(cpu) && !cpu.reads, "XGETBV requires operating system AVX support");
	}
	for (unsigned state : {0u, 2u, 4u}) {
		cpu = CPU{};
		cpu.xcr = state;
		result |= check(!PoseWideSupported(cpu), "missing XMM or YMM state declines");
	}
	cpu = CPU{};
	cpu.support = 0;
	result |= check(!PoseWideSupported(cpu), "AVX alone cannot select AVX2");
	rts::performance::UseNativeDefaults() = true;
	const auto wide = SelectWidePoseSampler();
	const bool supported = PoseWideAvailable();
	result |= check(bool(wide) == (supported && rts::performance::IsOne(std::getenv("RTS_POSE_WIDE"))) &&
		PoseWorldEnabled() == (supported && rts::performance::IsOne(std::getenv("RTS_POSE_WORLD"))),
		"wide sampling and world rows require independent explicit admission");
	const auto saved = _mm_getcsr();
	_mm_setcsr(_MM_MASK_MASK);
	WWMath::Init();
	if (wide) result |= wideGroupsParity(wide);
	result |= wideIntervalParity(wide);
	result |= wideWorldParity();
	WWMath::Shutdown();
	_mm_setcsr(saved);
	return result;
}
#endif

int packedIntervalParity()
{
	using namespace rts::animation;
	int result = check(!PoseIntervalStream::Current(), "pose pack requires the Zero Hour title marker");
	rts::performance::UseNativeDefaults() = true;
	auto *pack = PoseIntervalStream::Current();
	result |= check(bool(pack) == nativeSettingExpected("RTS_POSE_PACK"),
		"pose packing respects the title default and explicit overrides");
	if (!pack) return result;

	const unsigned saved = _mm_getcsr();
	const unsigned mode = _MM_MASK_MASK;
	_mm_setcsr(mode);
	WWMath::Init();
	RawFrameKey left[9], right[9];
	RawRotationArc arcs[9];
	RawPoseSample actual[9], expected[9];
	// Test diagonals in isolation so other bones cannot mask a difference
	// in sticky flags. Include subnormals and both sides of each power of
	// two through cancellation at 0.5 and the largest admissible sum.
	const auto diagonal = [&](unsigned bits, auto middle) {
		// Keep both operations within their own status window in Release.
		volatile float input = std::bit_cast<float>(bits);
		_mm_setcsr(mode | _MM_EXCEPT_DIV_ZERO);
		volatile int original = _mm_cvtsi128_si32(_mm_castps_si128(
			PoseDiagonal<decltype(middle)::value>(_mm_set1_ps(input))));
		const auto status = _mm_getcsr();
		_mm_setcsr(mode | _MM_EXCEPT_DIV_ZERO);
		volatile int packed = _mm_cvtsi128_si32(_mm_castps_si128(
			PoseDiagonal<decltype(middle)::value, true>(_mm_set1_ps(input))));
		return original == packed && _mm_getcsr() == status;
	};
	for (unsigned exponent = 0; exponent <= 132; ++exponent) {
		for (unsigned fraction : {0u, 1u, 0x3fffffu, 0x400000u, 0x7fffffu}) {
			if (exponent == 132 && fraction) break;
			const auto bits = (exponent << 23) | fraction;
			result |= check(diagonal(bits, std::false_type{}) && diagonal(bits, std::true_type{}),
				"packed diagonal and reference agree on bits and MXCSR");
		}
	}
	_mm_setcsr(mode);
	for (unsigned variant = 0; variant < 16; ++variant) {
		const auto id = NextPoseId();
		for (int i = 1; i < 9; ++i) {
			const bool linear = (variant & (1u << ((i - 1) % 4))) != 0;
			const float sign = i % 3 ? 1.0f : -1.0f;
			const float angle = 0.65f * i;
			left[i].Orientation.Set(-0.0f, 0.0f, 0.0f, 1.0f);
			if (linear) right[i].Orientation.Set(0.0f, 0.0f, -0.0f, sign);
			else right[i].Orientation.Set(0.0f, sinf(angle), 0.0f, cosf(angle));
			left[i].Visible = i % 3 != 0;
			left[i].Translated = i % 2 != 0;
			left[i].Translation.Set(-0.0f, 0.25f * i, -1.0f);
			right[i].Translation.Set(0.0f, 0.125f, 2.0f);
			// Linear arcs leave both fields untouched. Poison ignored positions
			// so an accidental copy into a mixed sine lookup is observable.
			arcs[i].Theta = arcs[i].InverseSine = std::bit_cast<float>(0x7f800001u);
			arcs[i].Prepare(left[i].Orientation, right[i].Orientation);
		}
		// A growing request must prepare the suffix before serving another
		// phase. Different fractional frames share only the interval.
		result |= check(pack->Find(id, mode, 5, 2, 0, 0.5f, left, right, arcs) != nullptr,
			"four-bone prefix is admitted");
		for (float ratio : {std::bit_cast<float>(0x00800000u), 0.00000011920929f,
				0.25f, 0.403f, 0.5f, 0.99999994f}) {
			const auto *groups = pack->Find(id, mode, 9, 2, 0, ratio, left, right, arcs);
			if (!groups) {
				result |= check(false, "all mixed linear and spherical layouts are admitted");
				break;
			}
			// Compare each group separately. An adjacent group could otherwise
			// hide a missing underflow or inexact flag in one lane arrangement.
			for (int group = 0; group < 2; ++group) {
				const int base = 1 + group * 4;
				result |= check(unsigned(_mm_movemask_ps(groups[group].Linear)) == variant,
					"every mixed angle layout reaches the four-column sampler");
				_mm_setcsr(mode | _MM_EXCEPT_DIV_ZERO);
				for (int i = base; i < base + 4; ++i) {
					Quaternion q;
					arcs[i].Sample(q, left[i].Orientation, right[i].Orientation, ratio);
					::Build_Matrix3D(q, expected[i].Rotation);
				}
				const unsigned status = _mm_getcsr();
				_mm_setcsr(mode | _MM_EXCEPT_DIV_ZERO);
				const bool ok = groups[group].Sample(ratio, actual + base);
				const unsigned sampled = _mm_getcsr();
				result |= check(ok, "ordinary interval groups run without the fallback sampler");
				if (!ok) continue;
				result |= check(sampled == status,
					"mixed angle sampling preserves each group's sticky flags");
				for (int i = base; i < base + 4; ++i)
					result |= check(!memcmp(&actual[i].Rotation, &expected[i].Rotation, sizeof(Matrix3D)),
						"mixed angle sampling keeps each spherical weight in its original lane");
			}
			_mm_setcsr(mode);
			const int end = SamplePackedKeys(left, right, arcs, ratio, 9, expected);
			const auto flags = _mm_getcsr();
			_mm_setcsr(mode);
			const int tail = SamplePackedKeys(left, right, arcs, ratio, 9, actual, pack, groups);
			const auto current = _mm_getcsr();
			result |= check(end == 9 && tail == end && flags == current,
				"four-column interpolation preserves FP status and coverage");
			for (int i = 1; i < 9; ++i)
				result |= check(actual[i].Visible == expected[i].Visible &&
					!memcmp(&actual[i].Translation, &expected[i].Translation, sizeof(Vector3)) &&
					!memcmp(&actual[i].Rotation, &expected[i].Rotation, sizeof(Matrix3D)),
					"packed rotation, translation and visibility match the ordinary sampler");
		}
	}
	const auto id = NextPoseId();
	for (unsigned controls : {mode | _MM_ROUND_UP, mode | 0x40u, mode | _MM_FLUSH_ZERO_MASK,
			mode & ~_MM_MASK_INVALID})
		result |= check(!pack->Find(id, controls, 9, 2, 0, 0.25f, left, right, arcs),
			"nonordinary FP controls use the existing path");
	for (float ratio : {0.0f, 1.0f, std::bit_cast<float>(1u), std::bit_cast<float>(0x7fc00001u)})
		result |= check(!pack->Find(id, mode, 9, 2, 0, ratio, left, right, arcs),
			"endpoints and exceptional phase ratios use the existing path");
	result |= check(!pack->Find(0, mode, 9, 2, 0, 0.25f, left, right, arcs),
		"a mutable clip has no interval identity");
	arcs[8] = {std::bit_cast<float>(0x7fc00001u), 1.0f, false, false};
	result |= check(!pack->Find(NextPoseId(), mode, 9, 2, 0, 0.25f, left, right, arcs),
		"an invalid angle cannot reach the sine table");
	arcs[8].Linear = true;
	left[8].Orientation.X = std::bit_cast<float>(0x7fc00001u);
	result |= check(!pack->Find(id, mode, 9, 2, 0, 0.25f, left, right, arcs) &&
		!pack->Find(id, mode, 9, 2, 0, 0.75f, left, right, arcs),
		"bad suffix does not publish a partially prepared interval");
	auto *stream = RawAnimationStream::Current();
	result |= check(stream != nullptr, "packed channel fixture needs the animation stream");
	if (stream) {
		KeyChannel channel;
		KeyNode nodes[64] = {};
		for (int i = 1; i < 64; ++i) {
			if (i % 3) nodes[i].Q = &channel;
			if (i % 2) nodes[i].Vis = &channel;
			if (i % 8 == 7) nodes[i].X = nodes[i].Z = &channel;
			if (i == 7) nodes[i].Y = &channel;
		}
		RawPoseSample live[64], oracle[64];
		const auto source = NextPoseId();
		const auto hash = unsigned(source) * 37u + 2;
		for (const int count : {5, 6, 7, 8, 9, 18, 24, 33, 64}) {
			// Grow one wrapping interval through every possible scalar tail.
			SampleRawKeys(nodes, source, mode, count, 3, 2.25f, live, stream, true);
			const RawFrameKey *a, *b;
			stream->ReadPair(nodes, source, count, 2, 0, a, b);
			const auto *ordinary = PrepareRawArcs(stream->Arcs, source, mode, count, 2, 0, a, b);
			for (float ratio : {0.125f, 0.5f, 0.859375f}) {
				_mm_setcsr(mode | _MM_EXCEPT_DIV_ZERO);
				InterpolateRawKeys(a, b, ordinary, ratio, count, oracle, true, nullptr, nullptr);
				const unsigned status = _mm_getcsr();
				const int reads = channel.Reads;
				_mm_setcsr(mode | _MM_EXCEPT_DIV_ZERO);
				const bool hit = pack->TrySample(*stream, source, mode, count, 2, 0, ratio, live);
				result |= check(hit && _mm_getcsr() == status && channel.Reads == reads,
					"warm channels preserve FP status without decoding either frame");
				if (!hit) continue;
				for (int i = 1; i < count; ++i)
					result |= check(live[i].Visible == oracle[i].Visible &&
						!memcmp(&live[i].Translation, &oracle[i].Translation, sizeof(Vector3)) &&
						!memcmp(&live[i].Rotation, &oracle[i].Rotation, sizeof(Matrix3D)),
						"direct grouped pose and scalar tail match raw keys bitwise");
			}
		}
		result |= check(!pack->TrySample(*stream, source, mode, 63, 2, 0, 0.5f, live) &&
			!pack->TrySample(*stream, source, mode, 64, 2, 3, 0.5f, live) &&
			!pack->TrySample(*stream, source, mode | _MM_ROUND_UP, 64, 2, 0, 0.5f, live) &&
			!pack->TrySample(*stream, source, mode, 64, 2, 0, 0.0f, live) &&
			!pack->TrySample(*stream, 0, mode, 64, 2, 0, 0.5f, live),
			"changed extent, wrap, rounding, endpoint and invalidation decline direct sampling");
		// Remove both decoded endpoints without touching the interval.
		// Resampling the final oracle phase must use no borrowed keys.
		for (unsigned frame : {2u, 0u})
			for (int way = 0; way < 4; ++way)
				stream->Keys.Lookup(hash - 2 + frame, {NextPoseId(), 0, frame, 0, 64});
		const int reads = channel.Reads;
		SampleRawKeys(nodes, source, mode, 64, 3, 2.859375f, live, stream, true);
		result |= check(channel.Reads == reads, "hot sampling survives eviction of both decoded frames");
		for (int i = 1; i < 64; ++i)
			result |= check(live[i].Visible == oracle[i].Visible &&
				!memcmp(&live[i].Translation, &oracle[i].Translation, sizeof(Vector3)) &&
				!memcmp(&live[i].Rotation, &oracle[i].Rotation, sizeof(Matrix3D)),
				"evicted wrapping keys keep exact local output");
		// Evict all arc ways independently of the transposed keys.
		for (int way = 0; way < 4; ++way)
			stream->Arcs.Lookup(hash, {NextPoseId(), mode, 2, 0, 64});
		result |= check(!pack->TrySample(*stream, source, mode, 64, 2, 0, 0.5f, live),
			"an arc eviction must restore ordinary FP preparation");
		SampleRawKeys(nodes, source, mode, 64, 3, 2.5f, live, stream, true);
		result |= check(channel.Reads > reads && pack->TrySample(*stream, source, mode, 64, 2, 0, 0.75f, live),
			"reconstituted arcs allow another phase");
		// Exercise all three tail channels with different translations and a
		// visibility transition. The wrapping 2 -> 0 case above has zero at
		// both ends, so it cannot detect a stale channel or an axis swap.
		{
			KeyChannel axis[3];
			KeyNode tail[8] = {};
			for (int n = 0; n < 3; ++n) {
				axis[n].Offset = 3.5f - n * 2.25f;
				tail[n + 5] = {&axis[n], &axis[(n + 1) % 3], &axis[(n + 2) % 3], &channel, &channel};
			}
			const auto changing = NextPoseId();
			SampleRawKeys(tail, changing, mode, 8, 3, 1.25f, live, stream, true);
			const RawFrameKey *from, *to;
			stream->ReadPair(tail, changing, 8, 1, 2, from, to);
			const auto *tailArcs = PrepareRawArcs(stream->Arcs, changing, mode, 8, 1, 2, from, to);
			for (float weight : {0.03125f, 0.5f, 0.875f}) {
				_mm_setcsr(mode);
				InterpolateRawKeys(from, to, tailArcs, weight, 8, oracle, true, nullptr, nullptr);
				const auto expectedStatus = _mm_getcsr();
				_mm_setcsr(mode);
				const bool hit = pack->TrySample(*stream, changing, mode, 8, 1, 2, weight, live);
				result |= check(hit && _mm_getcsr() == expectedStatus,
					"changing scalar tails reuse the interval with exact FP status");
				if (!hit) continue;
				for (int i = 5; i < 8; ++i)
					result |= check(live[i].Visible == oracle[i].Visible &&
						!memcmp(&live[i].Translation, &oracle[i].Translation, sizeof(Vector3)) &&
						!memcmp(&live[i].Rotation, &oracle[i].Rotation, sizeof(Matrix3D)),
						"scalar tail preserves each translation axis, visibility and rotation");
			}
		}
		const auto dense = NextPoseId();
		constexpr int full = PackedPoseInterval::MaxTranslations + 1;
		static_assert(full < 64);
		for (int i = 1; i <= full; ++i) nodes[i].X = &channel;
		SampleRawKeys(nodes, dense, mode, full, 3, 1.25f, live, stream, true);
		result |= check(pack->TrySample(*stream, dense, mode, full, 1, 2, 0.5f, live),
			"a fully populated translation table is usable");
		SampleRawKeys(nodes, dense, mode, full + 1, 3, 1.25f, live, stream, true);
		result |= check(!pack->TrySample(*stream, dense, mode, full + 1, 1, 2, 0.5f, live),
			"translation overflow uses ordinary decoded frames");
		PackedPoseInterval channels;
		const RawFrameKey *a, *b;
		stream->ReadPair(nodes, dense, 6, 1, 2, a, b);
		for (int i = 1; i < 6; ++i) {
			left[i] = a[i];
			right[i] = b[i];
		}
		channels.RecordChannels(6, left, right);
		result |= check(channels.Count == 6, "scalar tail recorded");
		right[5].Orientation.W = std::bit_cast<float>(0x7fc00001u);
		channels.RecordChannels(6, left, right);
		result |= check(!channels.Count, "exceptional tail declines cached channels");
		right[5] = b[5];
		left[1].Translation.Z = std::bit_cast<float>(0x7f800000u);
		channels.RecordChannels(6, left, right);
		result |= check(!channels.Count, "exceptional translation declines cached channels");
	}
	WWMath::Shutdown();
	_mm_setcsr(saved);
	return result;
}

#if !defined(_M_ARM64EC)
int posePageParity()
{
	using namespace rts::animation;
	int result = check(!PosePageEnabled(), "page requires the Zero Hour title");
	result |= check(!PivotPageEnabled(), "pivot page requires the Zero Hour title");
	rts::performance::UseNativeDefaults() = true;
	const bool requested = rts::performance::IsOne(std::getenv("RTS_POSE_PAGE"));
	result |= check(PosePageEnabled() == requested, "page requires exact opt-in");
	result |= check(PivotPageEnabled() == (requested && rts::performance::IsOne(std::getenv("RTS_PIVOT_PAGE"))),
		"pivot page requires both opt-ins");
	if (!requested) return result;
	auto *stream = RawAnimationStream::Current();
	if (!stream) return check(false, "pose fixture requires the animation cache");
	const unsigned saved = _mm_getcsr();
	const unsigned mode = _MM_MASK_MASK;
	_mm_setcsr(mode);
	WWMath::Init();
	const bool grouped = PoseIntervalStream::Current() != nullptr;
	constexpr int count = 18, frames = 7;
	KeyChannel channel;
	KeyNode nodes[count] = {};
	for (int i = 1; i < count; ++i) {
		nodes[i].X = nodes[i].Vis = &channel;
		if (i % 3) nodes[i].Q = &channel;
	}
	const auto id = NextPoseId();
	const float phase = 1.3125f;
	RawPoseSample expected[count], actual[count];
	const auto equal = [&] {
		for (int i = 1; i < count; ++i)
			if (actual[i].Visible != expected[i].Visible ||
				memcmp(&actual[i].Rotation, &expected[i].Rotation, sizeof(Matrix3D)) ||
				memcmp(&actual[i].Translation, &expected[i].Translation, sizeof(Vector3))) return false;
		return true;
	};
	std::unique_ptr<PosePage> page(new(std::nothrow) PosePage);
	if (!page) return check(false, "pose fixture storage");
	page->Reset(mode);
	result |= check(!page->Seed(*stream, id, frames, count, phase) && !channel.Reads,
		"a cold prediction never decodes a channel");
	SampleRawKeys(nodes, id, mode, count, frames, 1.25f, expected, stream, true);
	_mm_setcsr(mode);
	SampleRawKeys(nodes, id, mode, count, frames, phase, expected, stream, true);
	const unsigned status = _mm_getcsr();
	const int reads = channel.Reads;
	result |= check(page->Seed(*stream, id, frames, count, phase) &&
		!page->Seed(*stream, id, frames, count, phase) &&
		!page->Seed(*stream, 0, frames, count, phase) &&
		!page->Seed(*stream, id, frames, count, 1.0f) &&
		!page->Copy(id, mode, count, phase, grouped, actual), "duplicate, escaped, endpoint and incomplete bypass");
	_mm_setcsr(mode | _MM_ROUND_DOWN);
	page->Run();
	result |= check(_mm_getcsr() == (mode | _MM_ROUND_DOWN), "worker restores ambient FP controls");
	_mm_setcsr(mode);
	result |= check(!page->Copy(id + 1, mode, count, phase, grouped, actual) &&
		!page->Copy(id, mode, count, 1.3126f, grouped, actual) &&
		!page->Copy(id, mode, count - 1, phase, grouped, actual) &&
		!page->Copy(id, mode | _MM_ROUND_UP, count, phase, grouped, actual) &&
		!page->Copy(id, mode, count, phase, !grouped, actual), "all live proofs must match");
	_mm_setcsr(mode | _MM_EXCEPT_DIV_ZERO);
	result |= check(page->Copy(id, mode, count, phase, grouped, actual) &&
		_mm_getcsr() == (status | _MM_EXCEPT_DIV_ZERO) && equal() && reads == channel.Reads,
		"page matches rotations, translations, visibility and sticky exceptions");
	// Changing only MXCSR changes arc and interval admission. Exercise page
	// output against the original sampler under directed rounding and DAZ.
	for (unsigned controls : {mode | unsigned(_MM_ROUND_UP), mode | unsigned(_MM_ROUND_DOWN),
			mode | unsigned(_MM_ROUND_TOWARD_ZERO), mode | 0x40u, mode | unsigned(_MM_FLUSH_ZERO_MASK)}) {
		_mm_setcsr(controls);
		SampleRawKeys(nodes, id, controls, count, frames, phase, expected, stream, true);
		_mm_setcsr(controls | _MM_EXCEPT_DIV_ZERO);
		SampleRawKeys(nodes, id, controls, count, frames, phase, expected, stream, true);
		const unsigned flags = _mm_getcsr();
		page->Reset(controls);
		result |= check(page->Seed(*stream, id, frames, count, phase), "warm directed-rounding interval");
		_mm_setcsr(mode | _MM_EXCEPT_OVERFLOW);
		page->Run();
		result |= check(_mm_getcsr() == (mode | _MM_EXCEPT_OVERFLOW), "worker restores prior sticky flags");
		_mm_setcsr(controls | _MM_EXCEPT_DIV_ZERO);
		result |= check(page->Copy(id, controls, count, phase, false, actual) &&
			_mm_getcsr() == flags && equal(), "directed rounding and flush modes match the live sampler");
	}
	_mm_setcsr(mode);
	SampleRawKeys(nodes, id, mode, count, frames, phase, expected, stream, true);

	struct Bone {
		Bone *Parent = nullptr;
		Matrix3D BaseTransform{true}, Transform{true};
		bool Captured = false, IsVisible = false;
		bool Is_Captured() const { return Captured; }
		void Capture_Update() { Transform[0].W = 99.0f; }
	};
	if (PivotPageEnabled()) {
		constexpr int n = count + 2; // tail has transforms but no animation visibility channel
		Bone live[n], serial[n];
		for (int i = 1; i < n; ++i) {
			live[i].IsVisible = i % 2 == 0;
			live[i].BaseTransform[1].W = 0.931f * i;
			live[i].BaseTransform[2].X = -0.0f;
			serial[i] = live[i];
			live[i].Parent = &live[i / 2];
			serial[i].Parent = &serial[i / 2];
		}
		AppliedTreePose pose;
		pose.Record(nullptr, 0, live, n);
		const auto layout = pose.LayoutId();
		const float scale = 0.731f;
		for (int pass = 0; pass < 2; ++pass) {
			const auto prior = pose.ResultId();
			Matrix3D root(true);
			root[0].W = -0.0f;
			root[2].W = 17.375f + pass;
			live[0].Transform = serial[0].Transform = root;
			page->Reset(mode);
			result |= check(page->Seed(*stream, id, frames, count, phase) &&
				page->SeedPivots(id, phase, count, prior, layout, root, scale, live, n),
				"admit a parent-first unmodified layout");
			if (pass) result |= check(page->WarmTrees() == 1 && page->WarmIntervals() == 1,
				"reuse immutable base and interval records across a root change");
			page->Run();
			unsigned receipt = 0;
			result |= check(page->Copy(id, mode, count, phase, grouped, actual, &receipt),
				"the local pose issues a matching request receipt");
			Matrix3D changed = root;
			changed[0].W = 0.0f;
			const Matrix3D before = live[1].Transform;
			result |= check(!page->Apply(0, prior, layout, root, scale, live, n, actual, count) &&
				!page->Apply(receipt, prior + 1, layout, root, scale, live, n, actual, count) &&
				!page->Apply(receipt, prior, layout + 512, root, scale, live, n, actual, count) &&
				!page->Apply(receipt, prior, layout, changed, scale, live, n, actual, count) &&
				!page->Apply(receipt, prior, layout, root, -scale, live, n, actual, count) &&
				!page->Apply(receipt, prior, layout, root, scale, live, n - 1, actual, count) &&
				!memcmp(&before, &live[1].Transform, sizeof(before)), "failed proofs do not touch live pivots");
			_mm_setcsr(mode | _MM_ROUND_UP);
			result |= check(!page->Apply(receipt, prior, layout, root, scale, live, n, actual, count),
				"late rounding changes decline the world result");
			_mm_setcsr(mode | _MM_EXCEPT_DIV_ZERO);
			ApplyRawPose(serial, n, scale, expected, count);
			const auto flags = _mm_getcsr();
			_mm_setcsr(mode | _MM_EXCEPT_DIV_ZERO);
			result |= check(page->Apply(receipt, prior, layout, root, scale, live, n, actual, count) &&
				_mm_getcsr() == flags, "published world preserves sticky exceptions");
			for (int i = 0; i < n; ++i)
				result |= check(!memcmp(&serial[i].Transform, &live[i].Transform, sizeof(Matrix3D)) &&
					serial[i].IsVisible == live[i].IsVisible, "world and unsampled tail visibility match serial");
			pose.InvalidateResult();
			pose.Record(nullptr, 0, live, n);
			result |= check(pose.ResultId() != prior && pose.LayoutId() == layout,
				"ordinary evaluation preserves only layout identity");
		}
		pose.ControlChanged(2);
		live[2].Captured = true;
		result |= check(!pose.ResultId() && !pose.LayoutId(), "capture immediately withdraws both proofs");
		pose.Record(nullptr, 0, live, n);
		page->Reset(mode);
		result |= check(page->Seed(*stream, id, frames, count, phase) &&
			!page->SeedPivots(id, phase, count, pose.ResultId(), pose.LayoutId(), live[0].Transform, scale, live, n),
			"a captured branch stays on the live path even after reevaluation");
		pose.Invalidate();
		result |= check(!pose.LayoutId(), "scale invalidation withdraws the layout");
	}

	auto &jobs = rts::JobSystem::instance();
	rts::JobSystemConfig config = rts::JobSystem::startupConfig();
	config.workerCount = 1;
	result |= check(jobs.start(config), "start pose page worker");
	Bone rig[count], reference[count];
	for (int i = 1; i < count; ++i) {
		rig[i].Parent = &rig[i - 1];
		reference[i].Parent = &reference[i - 1];
	}
	const auto generation = NextPoseId();
	const auto gather = [&](PosePage &target, const RawAnimationStream &cache) {
		target.Seed(cache, id, frames, count, phase);
		if (target.HasPivots())
			target.SeedPivots(id, phase, count, generation, generation, rig[0].Transform, 1.0f, rig, count);
		for (int i = 1; i < 96; ++i) target.Seed(cache, id, frames, count, 1.0f + float(i) / 128);
	};
#if defined(RTS_BUILD_CORE_EXTRAS)
	for (unsigned fault : {4u, 5u, 6u}) {
		PosePageWindow rejected;
		rts_job_system_set_test_fault(fault, 1);
		rejected.Start(gather);
		rts_job_system_set_test_fault(0, 0);
		result |= check(!RawPoseReader::Active, "failed group or batch creation leaves no active reader");
	}
#endif
	{
		PosePageWindow window;
		_mm_setcsr(mode & ~_MM_MASK_INVALID);
		window.Start(gather);
		result |= check(!RawPoseReader::Active, "unmasked FP uses the ordinary path");
		_mm_setcsr(mode);
		bool nestedGathered = false;
		window.Start([&](PosePage &target, const RawAnimationStream &cache) {
			gather(target, cache);
			PosePageWindow nested;
			nested.Start([&](PosePage &, const RawAnimationStream &) { nestedGathered = true; });
		});
		result |= check(!nestedGathered, "nested gather cannot reset the in-flight producer page");
		const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
		bool ready = false;
		while (RawPoseReader::Active && std::chrono::steady_clock::now() < until) {
			if (window.Read(id, mode, count, phase, grouped, actual)) { ready = true; break; }
			std::this_thread::yield();
		}
		result |= check(ready && equal(), "a real worker publishes exact owner results");
		window.BeginSample();
		SampleRawKeys(nodes, id, mode, count, frames, phase, actual, stream, true);
		result |= check(equal(), "production sampling consumes a ready page");
		if (PivotPageEnabled()) {
			ApplyRawPose(reference, count, 1.0f, expected, count);
			result |= check(PosePageWindow::ForPivots() == &window &&
				!window.Apply(generation, generation, rig[0].Transform, 1.0f, rig, count, expected, count) &&
				window.Apply(generation, generation, rig[0].Transform, 1.0f, rig, count, actual, count) &&
				!window.Apply(generation, generation, rig[0].Transform, 1.0f, rig, count, actual, count),
				"one exact delivery admits one worker palette");
			for (int i = 1; i < count; ++i)
				result |= check(!memcmp(&rig[i].Transform, &reference[i].Transform, sizeof(Matrix3D)) &&
					rig[i].IsVisible == reference[i].IsVisible, "worker world and visibility match serial");
		}
	}
	result |= check(!RawPoseReader::Active && !PosePageWindow::Pending, "window releases the owner reader");
	// Hold the only worker so a render ends with its job still pending.
	struct Blocker final : rts::Job {
		std::atomic<bool> &Release;
		explicit Blocker(std::atomic<bool> &release) : Release(release) {}
		void execute(rts::JobContext &context) override {
			while (!Release.load() && !context.isCancellationRequested()) std::this_thread::yield();
		}
	};
	std::atomic<bool> release{false};
	auto blockGroup = jobs.createGroup();
	std::unique_ptr<Blocker> block(new Blocker(release));
	const auto blocked = jobs.trySubmit(block.get(), rts::JOB_PRIORITY_FRAME_CRITICAL, blockGroup);
	if (blocked.isValid()) {
		block.release();
		bool cancelled = false;
		{
			PosePageWindow late;
			late.Start(gather, [&](const rts::JobGroup &group) { cancelled = jobs.cancel(group); });
			result |= check(cancelled, "cancel after the scheduler accepts a held pose job");
			result |= check(RawPoseReader::Active == &late &&
				!late.Read(id, mode, count, phase, grouped, actual), "late page declines without waiting");
			SampleRawKeys(nodes, id, mode, count, frames, phase, actual, stream, true);
			result |= check(equal(), "ordered live fallback when the worker cannot start");
		}
		PosePageWindow next;
		next.Start(gather);
		result |= check(!RawPoseReader::Active, "a queued job retains its own page across render boundaries");
		release.store(true);
		const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
		while (jobs.outstandingJobCount() && std::chrono::steady_clock::now() < until)
			std::this_thread::yield();
		PosePageWindow recovered;
		recovered.Start(gather);
		result |= check(RawPoseReader::Active == &recovered,
			"a cancelled and drained page returns its storage for the next job");
	} else result |= check(false, "submit the late-job gate");
	release.store(true);
	jobs.shutdown();
	WWMath::Shutdown();
	_mm_setcsr(saved);
	return result;
}
#endif

int decodedKeyParity()
{
	using namespace rts::animation;
	WWMath::Init();
	int result = 0;
	KeyChannel channel;
	KeyNode nodes[] = {{}, {&channel, nullptr, &channel, &channel, &channel},
		{nullptr, &channel, nullptr, nullptr, nullptr}, {}, {nullptr, nullptr, nullptr, &channel, nullptr}};
	TestRawClip fallback;
	RawPoseSource source;
	source.Loaded();
	const int frames = 129; // Both endpoints of the last interval map to the same set.
	const float phases[] = {1.25f, 1.75f, 2.25f, 2.0f, 3.25f, 3.75f, 128.875f, 128.25f, 0.125f, 1.0f};
	for (unsigned test = 0; test < sizeof(phases) / sizeof(phases[0]); ++test) {
		const float frame = phases[test];
		const int before = channel.Reads;
		const RawPoseSample *actual = SampleRawPose(fallback, source, 5, frame, nodes, frames);
		if (!actual) {
			result |= check(false, "decoded frame eligibility");
			break;
		}
		if (test == 0) result |= check(channel.Reads - before == 12, "decode two sparse endpoint pages");
		if (test == 1) result |= check(channel.Reads == before, "second fractional phase reuses both keys");
		if (test == 2) result |= check(channel.Reads - before == 6, "adjacent interval reads one new key");
		const int first = static_cast<int>(frame);
		const int second = first + 1 == frames ? 0 : first + 1;
		const float ratio = frame - static_cast<float>(first);
		for (int i = 1; i < 5; ++i) {
			const KeyNode &node = nodes[i];
			Vector3 translation(0.0f, 0.0f, 0.0f);
			if (node.X || node.Y || node.Z) {
				Vector3 a(0.0f, 0.0f, 0.0f), b(0.0f, 0.0f, 0.0f);
				KeyChannel *axes[] = {node.X, node.Y, node.Z};
				for (int axis = 0; axis < 3; ++axis) {
					if (!axes[axis]) continue;
					axes[axis]->Get_Vector(first, &a[axis]);
					axes[axis]->Get_Vector(second, &b[axis]);
				}
				if (ratio == 0.0f) translation = a;
				else Vector3::Lerp(a, b, ratio, &translation);
			}
			Quaternion a(true), b(true), q;
			if (node.Q) {
				node.Q->Get_Vector_As_Quat(first, a);
				node.Q->Get_Vector_As_Quat(second, b);
			}
			if (ratio == 0.0f) q = a;
			else Fast_Slerp(q, a, b, ratio);
			Matrix3D rotation;
			Build_Matrix3D(q, rotation);
			const bool visible = !node.Vis || node.Vis->Get_Bit(first) == 1;
			result |= check(!memcmp(&translation, &actual[i].Translation, sizeof(translation)) &&
				!memcmp(&rotation, &actual[i].Rotation, sizeof(rotation)) && actual[i].Visible == visible,
				"decoded keys match direct interpolation including hemisphere, wrap and sparse channels");
		}
	}
	result |= check(!fallback.Reads, "eligible raw keys avoid per-pivot virtual reads");
	source.Invalidate();
	result |= check(!SampleRawPose(fallback, source, 5, 1.0f, nodes, frames), "escaped raw key bypass");
	source.Loaded();
	channel.Offset = 47.0f;
	const RawPoseSample *loaded = SampleRawPose(fallback, source, 5, 1.0f, nodes, frames);
	result |= check(loaded && loaded[1].Translation.X == 47.0f + 0.0317f, "reload discards old raw keys");
	SampleRawPose(fallback, source, 5, -0.25f, nodes, frames);
	result |= check(fallback.Reads == 12, "out-of-range phase keeps original reader");

	const auto id = NextPoseId();
	for (int i = 0; i < 4; ++i) ReadRawFrame(nodes, id, 5, i * 128, nullptr);
	const int before = channel.Reads;
	for (int i = 0; i < 4; ++i) ReadRawFrame(nodes, id, 5, i * 128, nullptr);
	result |= check(channel.Reads == before, "four formerly colliding frame keys coexist");
	const RawFrameKey *first = ReadRawFrame(nodes, id, 5, 0, nullptr);
	const RawFrameKey *other = ReadRawFrame(nodes, id, 5, 512, first);
	result |= check(first != other && first[1].Translation.X == channel.Offset &&
		other[1].Translation.X == 512.0f * 0.0317f + channel.Offset,
		"full sets retain the pinned endpoint while decoding the wrap key");
	WWMath::Shutdown();
	return result;
}

int streamedKeyParity()
{
	using namespace rts::animation;
	RawAnimationStream *stream = RawAnimationStream::Current();
	if (!stream) return check(false, "the stream test requires successful opt-in admission");
	WWMath::Init();
	const unsigned saved = _mm_getcsr();
	const unsigned mode = (saved | _MM_MASK_MASK) & ~_MM_ROUND_MASK;
	_mm_setcsr(mode);
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	const char *option = std::getenv("RTS_POSE_HOT");
	const bool hot = rts::performance::UseNativeDefaults() && option && !strcmp(option, "1");
#else
	const bool hot = false;
#endif
	int result = check(PoseHotEnabled() == hot && bool(stream->Hot) == hot,
		"dense pose storage requires the native title and an exact opt-in");
	TestRawClip fallback;
	RawPoseSource source;
	source.Loaded();
	KeyChannel actual, reference;
	KeyNode nodes[64] = {}, oracle[64] = {};
	for (int i = 1; i < 64; ++i) {
		nodes[i] = {&actual, nullptr, nullptr, &actual, &actual};
		oracle[i] = {&reference, nullptr, nullptr, &reference, &reference};
	}
	auto compare = [&](int count, int frames, float phase) {
		RawPoseSample expected[64];
		// Fresh identity forces a cold decode through the original small cache.
		SampleRawKeys(oracle, NextPoseId(), _mm_getcsr() & ~_MM_EXCEPT_MASK, count, frames, phase, expected);
		const RawPoseSample *out = SampleRawPose(fallback, source, count, phase, nodes, frames);
		if (!out) return check(false, "streamed sample exists");
		for (int i = 1; i < count; ++i) {
			if (out[i].Visible != expected[i].Visible ||
				memcmp(&out[i].Translation, &expected[i].Translation, sizeof(Vector3)) ||
				memcmp(&out[i].Rotation, &expected[i].Rotation, sizeof(Matrix3D)))
				return check(false, "stream matches cold translation, rotation and visibility bits");
		}
		return 0;
	};
	for (int i = 0; i < 512; ++i) result |= compare(5, 513, i + 0.25f);
	const int reads = actual.Reads;
	result |= check(reads == 513 * 4 * 3, "adjacent intervals decode each requested key once");
	for (int i = 0; i < 512; ++i) result |= compare(5, 513, i + 0.625f);
	result |= check(actual.Reads == reads, "512 recurring intervals need no further channel fetches");
	result |= compare(3, 513, 512.875f);
	result |= compare(64, 513, 512.875f);
	result |= compare(3, 513, 512.875f);
	if (auto *lanes = PoseLaneCounters::Current())
		result |= check(lanes->Hits && lanes->Queries > lanes->Hits,
			"exact stream phase hits and cold fills are tracked independently");
	for (unsigned rounding : {_MM_ROUND_DOWN, _MM_ROUND_UP, _MM_ROUND_TOWARD_ZERO}) {
		_mm_setcsr(mode | rounding);
		result |= compare(64, 513, 512.875f);
	}
	_mm_setcsr(mode);
	// Force all four ways of one set to hold colliding endpoints. The
	// second lookup must not overwrite the first page on a wrapping pair.
	const auto id = NextPoseId();
	const RawFrameKey *a, *b;
	for (int i = 0; i < 4; ++i) stream->ReadPair(nodes, id, 5, 512 * i, 512 * i, a, b);
	stream->ReadPair(nodes, id, 5, 0, 2048, a, b);
	result |= check(a != b && a[1].Translation.X == 0.0f && b[1].Translation.X == 2048 * 0.0317f,
		"the first endpoint remains pinned under a full-set collision");
	source.Invalidate();
	result |= check(!SampleRawPose(fallback, source, 5, 0.25f, nodes, 513), "mutable clip bypass");
	actual.Offset = reference.Offset = 7.5f;
	source.Loaded();
	result |= compare(64, 513, 512.875f);
	source.Loaded();
	result |= compare(64, 1, 0.5f);
	result |= compare(64, 1, 0.0f);
	source.Loaded();
	constexpr int width = HotPosePages::Width;
	constexpr float phase = 0.375f;
	auto *lanes = PoseLaneCounters::Current();
	const auto queries = lanes ? lanes->HotQueries : 0;
	const auto hits = lanes ? lanes->HotHits : 0;
	result |= compare(width, 513, phase);
	const auto *shortPage = SampleRawPose(fallback, source, 3, phase, nodes, 513);
	bool dense = false;
	if (stream->Hot) {
		for (const auto &slot : stream->Hot->Slots)
			dense |= shortPage == slot;
	}
	result |= check(shortPage && dense == hot, "short prefix uses the published dense way");
	result |= compare(width + 1, 513, phase);
	const auto *longPage = SampleRawPose(fallback, source, 3, phase, nodes, 513);
	result |= check(longPage && (longPage != shortPage) == hot &&
		longPage == SampleRawPose(fallback, source, width + 1, phase, nodes, 513),
		"growing across the dense boundary retains the full page on prefix hits");
	if (lanes)
		result |= check(lanes->HotQueries == queries + (hot ? 2 : 0) && lanes->HotHits == hits + (hot ? 1 : 0),
			"dense counters exclude hits on prefixes of full pages");
	result |= check(!fallback.Reads, "streamed samples never dispatch virtual readers");
	_mm_setcsr(saved);
	WWMath::Shutdown();
	return result;
}

struct TestRawPivot
{
	TestRawPivot *Parent;
	Matrix3D BaseTransform;
	Matrix3D Transform;
	bool IsVisible;
	bool Captured;
	bool Is_Captured() const { return Captured; }
	void Capture_Update() { Transform.Translate(Vector3(-2.03f, 0.17f, 0.0031f)); }
};

#if !defined(_M_ARM64EC)
int poseColumnParity()
{
	using namespace rts::animation;
	int result = check(!PoseColumnsEnabled(), "columns require the Zero Hour title marker");
	rts::performance::UseNativeDefaults() = true;
	const bool enabled = rts::performance::IsOne(std::getenv("RTS_POSE_COLUMNS"));
	auto *stream = RawAnimationStream::Current();
	auto *pack = PoseIntervalStream::Current();
	if (!stream || !pack) return check(false, "column fixture requires both streams");
	result |= check(PoseColumnsEnabled() == enabled && bool(stream->Columns) == enabled,
		"only an explicit one selects column storage");
	const unsigned saved = _mm_getcsr();
	const unsigned mode = _MM_MASK_MASK;
	_mm_setcsr(mode);
	WWMath::Init();

	TestRawClip clip;
	KeyChannel channel;
	KeyNode nodes[64] = {};
	for (int i = 1; i < 64; ++i) {
		if (i & 1) nodes[i].Y = &channel;
		if (i % 3) nodes[i].Q = &channel;
		if (i % 5) nodes[i].Vis = &channel;
	}
	RawPoseSource source;
	PoseScratch scratch;
	RawPoseSample reference[64];
	const auto equal = [&](const RawPoseSample *actual, int count) {
		if (!actual) return false;
		for (int i = 1; i < count; ++i) {
			if (actual[i].Visible != reference[i].Visible ||
				memcmp(&actual[i].Rotation, &reference[i].Rotation, sizeof(Matrix3D)) ||
				memcmp(&actual[i].Translation, &reference[i].Translation, sizeof(Vector3))) return false;
		}
		return true;
	};
	struct Reader : RawPoseReader {
		unsigned calls = 0;
		KeyNode *nodes = nullptr;
		RawPoseSource nestedSource;
		TestRawClip nestedClip;
		const RawPoseSample *nested = nullptr;
		bool Read(unsigned long long, unsigned, int count, float, bool, RawPoseSample *out) override
		{
			++calls;
			if (nodes) nested = SampleRawPose(nestedClip, nestedSource, count, 1.0f, nodes, 3);
			for (int i = 1; i < count; ++i) {
				out[i].Rotation = Matrix3D(true);
				out[i].Translation.Set(17.0f, 0.0f, -0.0f);
				out[i].Visible = false;
			}
			if (nodes) out[1].Translation.Y = std::bit_cast<float>(0x7fc12345u);
			return true;
		}
	} reader;
	const auto read = [&](int count, float frame) {
		return SampleRawPose(clip, source, count, frame, nodes, 3, nullptr, &scratch);
	};
	for (const int count : {9, 10, 11, 12, 21, 29, 30, 32, 61, 62, 63, 64}) {
		source.Loaded(nodes, count);
		const auto *seed = read(count, 1.125f);
		result |= check(seed && seed != scratch.Bones, "cold interval retains ordinary storage");
		for (const float phase : {1.25f, 1.4375f, 1.875f}) {
			_mm_setcsr(mode | _MM_EXCEPT_DIV_ZERO);
			if (!pack->TrySample(*stream, source.Id(), mode, count, 1, 2, phase - 1.0f, reference)) {
				result |= check(false, "expected a warm complete interval");
				continue;
			}
			const auto status = _mm_getcsr();
			const int reads = channel.Reads;
			_mm_setcsr(mode | _MM_EXCEPT_DIV_ZERO);
			const auto *sample = read(count, phase);
			result |= check(_mm_getcsr() == status && equal(sample, count) &&
				(sample == scratch.Bones) == enabled && channel.Reads == reads,
				"tree sample matches the ordinary writer, flags, and channel reads");
			// A prefix hit must not change the grouped/scalar tail boundary.
			for (int i = 1; i < count; ++i) {
				scratch.Bones[i].Rotation.Make_Identity();
				scratch.Bones[i].Translation.Set(-19.0f, -2.0f, -3.0f);
			}
			auto *prior = RawPoseReader::Active;
			RawPoseReader::Active = &reader;
			const auto calls = reader.calls;
			_mm_setcsr(mode | _MM_EXCEPT_INVALID);
			const auto *prefix = SampleRawPose(clip, source, 6, phase, nodes, 3);
			RawPoseReader::Active = prior;
			const auto *whole = read(count, phase);
			result |= check(_mm_getcsr() == (mode | _MM_EXCEPT_INVALID) &&
				prefix == whole && whole != scratch.Bones && equal(whole, count) &&
				reader.calls == calls && channel.Reads == reads,
				"prefix promotion preserves complete payload, reader boundary and clean hit status");
		}
	}
	// Five phases targeting one four-way set must evict the first.
	// The keyframe interval itself stays hot for the entire probe.
	source.Loaded(nodes, 64);
	read(64, 1.125f);
	const auto bucket = [](float phase) {
		const auto x = std::bit_cast<unsigned>(phase);
		return ((x ^ (x >> 16)) * 0x9e3779b9u) >> 25;
	};
	constexpr float original = 1.25f;
	read(64, original);
	int collisions = 0;
	for (unsigned i = 1; i <= 4096 && collisions < 4; ++i) {
		const float phase = std::bit_cast<float>(std::bit_cast<unsigned>(original) + i);
		if (bucket(phase) == bucket(original)) {
			read(64, phase);
			++collisions;
		}
	}
	const auto *replaced = read(64, original);
	result |= check(collisions == 4 && replaced && (replaced == scratch.Bones) == enabled &&
		pack->TrySample(*stream, source.Id(), mode, 64, 1, 2, 0.25f, reference) &&
		equal(replaced, 64), "four-way eviction rebuilds the phase from the correct interval");

	// A larger same-key request replaces a compact slot in place.
	source.Loaded(nodes, 64);
	read(9, 1.125f);
	read(9, 1.25f);
	auto *prior = RawPoseReader::Active;
	RawPoseReader::Active = &reader;
	const auto *page = read(64, 1.25f);
	RawPoseReader::Active = prior;
	result |= check(page && page != scratch.Bones && page[63].Translation.X == 17.0f &&
		read(9, 1.25f) == page && page[1].Translation.X == 17.0f && reader.calls == 1 &&
		!source.Untranslated(), "reader replacement clears compact metadata and offset proof");
	_mm_setcsr(mode | _MM_ROUND_UP);
	const auto *rounded = read(64, 1.3125f);
	result |= check(rounded && rounded != scratch.Bones, "nonstandard MXCSR bypasses capture");
	_mm_setcsr(mode);
	result |= check(read(64, 1.0f) != scratch.Bones, "integer phase bypasses capture");
	const auto *pending = read(64, 1.625f);
	result |= check(pending && (pending == scratch.Bones) == enabled, "capture before reload");
	source.Invalidate();
	result |= check(!read(64, 1.625f), "escaped channels cannot return old column data");
	source.Loaded(nodes, 64);
	const auto *fresh = read(64, 1.625f);
	result |= check(fresh && fresh != scratch.Bones && !clip.Reads,
		"fresh source starts cold and bypasses virtual channels");

	// A nested integer sample skips the reader without borrowing its output.
	reader.nodes = nodes;
	reader.nestedSource.Loaded();
	RawPoseReader::Active = &reader;
	const auto *outer = read(HotPosePages::Width, 1.375f);
	RawPoseReader::Active = prior;
	result |= check(outer && reader.nested && reader.nested != outer &&
		reader.nested == SampleRawPose(reader.nestedClip, reader.nestedSource, 3, 1.0f, nodes, 3) &&
		reader.nested[1].Translation.Y == 0.0317f && outer == read(3, 1.375f) &&
		std::bit_cast<unsigned>(outer[1].Translation.Y) == 0x7fc12345u,
		"nested reads retain separate pages and preserve reader NaN payloads on prefix hits");

	WWMath::Shutdown();
	_mm_setcsr(saved);
	return result;
}

int clipOffsetParity(bool enabled)
{
	using namespace rts::animation;
	KeyNode nodes[65] = {};
	KeyChannel channel;
	nodes[2].X = nodes[7].Y = nodes[62].Z = &channel;
	nodes[3].Q = nodes[63].Vis = &channel;
	constexpr auto missing = AppliedTreePose::AllChildren & ~((1ull << 2) | (1ull << 7) | (1ull << 62));
	RawPoseSource source;
	source.Loaded(nodes, 65);
	int result = check(source.Untranslated() == (enabled ? missing : 0) && !channel.Reads,
		"immutable clip checks XYZ presence once, without reading keys or shifting beyond bit 63");
	if (!enabled) return result;

	TestRawClip fallback;
	const unsigned saved = _mm_getcsr();
	_mm_setcsr(_MM_MASK_MASK);
	WWMath::Init();
	for (const float frame : {0.0f, 1.25f, 1.875f, 2.0f, 1.25f}) {
		const auto *samples = SampleRawPose(fallback, source, 64, frame, nodes, 3);
		if (!samples) { result |= check(false, "eligible sparse channel layout"); break; }
		for (int i = 1; i < 64; ++i)
			if (missing & (1ull << i))
				result |= check(SharesRotationOffset(samples[i]), "untranslated keys publish positive zero offsets");
		for (const float scale : {0.317f, -1.0f}) {
			TestRawPivot live[66], reference[66];
			for (int i = 0; i < 66; ++i) {
				auto &p = live[i];
				p.Parent = &live[i / 2];
				p.Transform = Matrix3D(true);
				p.Transform[0].Set(-1.0f, -1.0f, -1.0f, -0.0f);
				p.BaseTransform = Matrix3D(true);
				if (i > 1) p.BaseTransform[1].Set(0.5f, -0.41f, 0.0f, i * 0.125f);
				p.IsVisible = i % 2 == 0;
				p.Captured = i == 3 || i == 65;
				reference[i] = p;
				reference[i].Parent = &reference[i / 2];
			}
			_mm_setcsr(_MM_MASK_MASK | _MM_EXCEPT_DIV_ZERO);
			ApplyRawPose(reference, 66, scale, samples, 64);
			const auto status = _mm_getcsr();
			_mm_setcsr(_MM_MASK_MASK | _MM_EXCEPT_DIV_ZERO);
			ApplyRawPose(live, 66, scale, samples, 64, AppliedTreePose::All, &source);
			result |= check(status == _mm_getcsr(), "clip offsets retain sticky exception flags");
			for (int i = 0; i < 66; ++i)
				result |= check(reference[i].IsVisible == live[i].IsVisible &&
					!memcmp(&reference[i].Transform, &live[i].Transform, sizeof(Matrix3D)),
					"clip offsets preserve signed zero, animated controls and the unanimated tail");
		}
	}
	result |= check(!fallback.Reads, "clip offset tests exercise the built-in key path");
	RawPoseSample separate[2];
	separate[1].Rotation = Matrix3D(true);
	separate[1].Translation.Set(0.0f, 0.0f, 0.0f);
	separate[1].Visible = true;
	TestRawPivot pair[2] = {};
	pair[0].Transform = pair[1].BaseTransform = Matrix3D(true);
	pair[1].Parent = pair;
	for (unsigned x : {0x7fc00011u, 0x7f800022u, 0x7f800000u, 0x80000001u}) {
		// Distinct payloads distinguish a changed operand order in the
		// scalar translation dot from the packed fourth rotation lane.
		pair[1].BaseTransform[0].Set(std::bit_cast<float>(x), std::bit_cast<float>(0xffc00033u),
			std::bit_cast<float>(0x7fc00044u), -0.0f);
		_mm_setcsr(_MM_MASK_MASK | _MM_EXCEPT_DIV_ZERO);
		ApplyRawPose(pair, 2, 1.0f, separate, 2);
		const auto status = _mm_getcsr();
		const Matrix3D reference = pair[1].Transform;
		_mm_setcsr(_MM_MASK_MASK | _MM_EXCEPT_DIV_ZERO);
		ApplyRawPose(pair, 2, 1.0f, separate, 2, AppliedTreePose::All, &source);
		result |= check(status == _mm_getcsr() && !memcmp(&reference, &pair[1].Transform, sizeof(Matrix3D)),
			"clip offsets preserve exceptional XYZ payloads and isolated flags");
	}
	pair[1].BaseTransform = Matrix3D(true);
	// An independent page can supply a translation even for a bone with
	// no original channel. Never infer its value from the loaded clip.
	struct Reader : RawPoseReader {
		int calls = 0;
		bool Read(unsigned long long, unsigned, int count, float, bool, RawPoseSample *out) override
		{
			if (++calls == 1) return false;
			for (int i = 1; i < count; ++i) {
				out[i].Rotation = Matrix3D(true);
				out[i].Translation.Set(static_cast<float>(i), 0.0f, 0.0f);
				out[i].Visible = true;
			}
			return true;
		}
	} reader;
	separate[1].Translation.Set(1.0f, 0.0f, 0.0f);
	const auto id = source.Id();
	auto *previous = RawPoseReader::Active;
	RawPoseReader::Active = &reader;
	ApplyRawPose(pair, 2, 1.0f, separate, 2, AppliedTreePose::All, &source);
	result |= check(pair[1].Transform[0].W == 1.0f, "independent page keeps the live translation");
	const auto *declined = SampleRawPose(fallback, source, 9, 0.25f, nodes, 3);
	result |= check(declined && reader.calls == 1 && source.Untranslated() == missing,
		"declined reader retains the built-in channel proof");
	const auto *delivered = SampleRawPose(fallback, source, 9, 0.375f, nodes, 3);
	RawPoseReader::Active = previous;
	result |= check(delivered && reader.calls == 2 && source.Id() == id && !source.Untranslated(),
		"delivered reader withdraws only the offset proof before publication");
	for (const int count : {9, 2}) {
		const auto *cached = SampleRawPose(fallback, source, count, 0.375f, nodes, 3);
		if (!cached) { result |= check(false, "reader cache hit"); break; }
		TestRawPivot updated[10] = {};
		updated[0].Transform = Matrix3D(true);
		for (int i = 1; i < 10; ++i) {
			updated[i].Parent = updated;
			updated[i].BaseTransform = Matrix3D(true);
		}
		ApplyRawPose(updated, 10, 1.0f, cached, count, AppliedTreePose::All, &source);
		result |= check(cached == delivered && updated[1].Transform[0].W == 1.0f &&
			updated[count - 1].Transform[0].W == float(count - 1) && updated[count].Transform[0].W == 0.0f,
			"exact and prefix cache hits preserve reader translations and the unanimated suffix after exit");
	}
	source.Loaded(nodes, 65);
	const auto *reloaded = SampleRawPose(fallback, source, 9, 0.375f, nodes, 3);
	result |= check(source.Id() != id && source.Untranslated() == missing &&
		reloaded && reloaded[1].Translation.X == 0.0f, "new load restores proof without reviving reader data");
	WWMath::Shutdown();
	_mm_setcsr(saved);
	source.Invalidate();
	result |= check(!source.Untranslated(), "writable escape revokes clip offsets immediately");
	nodes[1].Z = &channel;
	source.Loaded(nodes, 3);
	result |= check(!source.Untranslated(), "short reload drops all earlier channel proofs");
	source.Loaded(nodes, 4);
	result |= check(source.Untranslated() == (1ull << 3), "reload rebuilds proof from current XYZ bindings");
	source.Loaded();
	result |= check(!source.Untranslated(), "opaque readers have no inferred offsets");
	return result;
}

int poseMatrixParity()
{
	using namespace rts::animation;
	const unsigned saved = _mm_getcsr();
	Matrix3D parent, base;
	parent[0].Set(-1.0f, -1.0f, -1.0f, -0.0f);
	parent[1].Set(0.5f, 1.25f, -0.25f, 0.125f);
	parent[2].Set(0.125f, -0.5f, 0.75f, -1.5f);
	base[0].Set(0.5f, -0.375f, 0.625f, 0.0f);
	base[1].Set(0.0f, -0.25f, 0.0f, 0.0f);
	base[2].Set(-0.5f, 0.875f, -0.5f, 0.0f);
	for (unsigned rounding : {_MM_ROUND_NEAREST, _MM_ROUND_DOWN, _MM_ROUND_UP, _MM_ROUND_TOWARD_ZERO}) {
		for (unsigned denorm : {0u, 0x40u, 0x8000u, 0x8040u}) {
			const auto mode = _MM_MASK_MASK | rounding | denorm | _MM_EXCEPT_DIV_ZERO;
			for (unsigned bits : {0u, 0x80000000u, 1u, 0x80000001u, 0x00800000u, 0x3f800001u,
					0x7f7fffffu, 0x7f800000u, 0x7fc00013u, 0xff800021u}) {
				volatile float input = std::bit_cast<float>(bits);
				for (int path = 0; path < 3; ++path) {
					// Base only, general sample, then the ordinary shared offset.
					if (path == 2 && (rounding || denorm)) continue;
					RawPoseSample sample;
					sample.Visible = true;
					sample.Rotation[0].Set(0.5f, -0.5f, 0.25f, 0.0f);
					sample.Rotation[1].Set(0.0f, 0.75f, -0.25f, 0.0f);
					sample.Rotation[2].Set(-1.0f, 0.5f, 0.5f, 0.0f);
					if (path == 1) sample.Translation.Set(0.125f, -0.75f, 1.25f);
					else sample.Translation.Set(0.0f, 0.0f, 0.0f);
					Matrix3D expected;
					_mm_setcsr(mode);
					base[1].X = input;
					Matrix3D::Multiply(parent, base, &expected);
					if (path) {
						expected.Translate(sample.Translation * 0.75f);
						expected.postMul(sample.Rotation);
					}
					const auto status = _mm_getcsr();
					// Each source can be the destination, including the last
					// right operand whose rows are needed for all three stores.
					for (int alias = 0; alias < (path ? 4 : 3); ++alias) {
						Matrix3D left = parent, right = base, distinct;
						auto local = sample;
						Matrix3D *destinations[] = {&distinct, &left, &right, &local.Rotation};
						auto &out = *destinations[alias];
						_mm_setcsr(mode);
						right[1].X = input;
						if (!path) MultiplyPose(left, right, out);
						else if (path == 1) ApplySample(left, right, local, 0.75f, out);
						else ApplySample<true>(left, right, local, 0.75f, out);
						const unsigned actual = _mm_getcsr();
						if (status != actual || memcmp(&out, &expected, sizeof(out))) {
							_mm_setcsr(saved);
							fprintf(stderr, "pose path=%d alias=%d bits=%08x MXCSR=%04x expected=%04x\n",
								path, alias, bits, actual, status);
							return check(false, "pose rows match matrix operations and MXCSR for every destination alias");
						}
					}
				}
			}
		}
	}
	_mm_setcsr(saved);
	return 0;
}

int poseRowParity()
{
	using namespace rts::animation;
	int result = check(!SharedPoseRowsEnabled() && !rts::render::PlayerPoseHintsEnabled(),
		"pose rows and predictions require Zero Hour startup");
	result |= poseMatrixParity();
	rts::performance::UseNativeDefaults() = true;
	const bool enabled = rts::performance::IsOne(std::getenv("RTS_POSE_ROWS"));
	result |= check(SharedPoseRowsEnabled() == enabled, "only an explicit one enables shared pose rows");
	result |= clipOffsetParity(!std::getenv("RTS_POSE_ROWS") && nativeSettingExpected("RTS_POSE_KEYS") &&
		nativeSettingExpected("RTS_ANIM_STREAM"));
	const unsigned saved = _mm_getcsr();
	const unsigned mode = _MM_MASK_MASK;
	_mm_setcsr(mode | _MM_EXCEPT_DIV_ZERO);
	result |= check(CanSharePoseRows(1.0f) && CanSharePoseRows(0.317f),
		"ordinary positive scales admit shared rows with sticky flags");
	for (float scale : {-1.0f, -0.0f, 0.0f, std::bit_cast<float>(1u),
			std::bit_cast<float>(0x7f800000u), std::bit_cast<float>(0x7fc00001u)})
		result |= check(!CanSharePoseRows(scale), "unexpected scale uses the full translation");
	for (unsigned controls : {mode | _MM_ROUND_DOWN, mode | _MM_FLUSH_ZERO_MASK,
			mode | 0x40u, mode & ~_MM_MASK_INVALID}) {
		_mm_setcsr(controls);
		result |= check(!CanSharePoseRows(1.0f), "nonordinary FP mode retains the original row kernel");
	}
	_mm_setcsr(mode);
	const float tiny = std::bit_cast<float>(1u);
	// Isolate one sample at a time. Flags from a later bone must not
	// conceal lost denormal/invalid flags on the fourth lane.
	if (enabled) {
		RawPoseSample zero;
		zero.Translation.Set(0.0f, 0.0f, 0.0f);
		zero.Rotation = Matrix3D(true);
		zero.Visible = true;
		for (unsigned bits : {0u, 0x80000000u, 1u, 0x80000001u, 0x00800000u, 0x3f800000u,
				0x7f7fffffu, 0x7f800000u, 0x7fc00001u, 0x7f800001u}) {
			Matrix3D parent(true), base(true), reference, live;
			parent[0].Set(-1.0f, -1.0f, -1.0f, -0.0f);
			volatile float input = std::bit_cast<float>(bits);
			_mm_setcsr(mode | _MM_EXCEPT_DIV_ZERO);
			base[0].W = input;
			ApplySample(parent, base, zero, 1.0f, reference);
			const auto status = _mm_getcsr();
			_mm_setcsr(mode | _MM_EXCEPT_DIV_ZERO);
			base[0].W = input;
			ApplySample<true>(parent, base, zero, 1.0f, live);
			result |= check(_mm_getcsr() == status && !memcmp(&live, &reference, sizeof(live)),
				"shared rows preserve isolated W bits and FP status");
			if (!bits) result |= check(std::bit_cast<unsigned>(live[0].W) == 0x80000000u,
				"negative-zero position survives both offsets");
		}
	}
	RawPoseSample samples[16];
	for (int i = 1; i < 16; ++i) {
		auto &s = samples[i];
		s.Rotation = Matrix3D(true);
		s.Rotation[0].Set(0.7f, -0.4f, tiny, 0.0f);
		s.Rotation[1].Set(0.2f, 0.91f, -0.0f, 0.0f);
		s.Translation.Set(0.0f, 0.0f, 0.0f);
		if (i == 4) s.Translation.Y = -0.0f;
		if (i == 5) s.Translation.X = 2.25f;
		if (i == 6) s.Rotation[2].W = -0.0f;
		if (i == 7) s.Rotation[0].W = tiny;
		s.Visible = i % 3 != 0;
		result |= check(SharesRotationOffset(s) == (i < 4 || i > 7),
			"offset proof distinguishes signed zeros, small terms and real displacement");
	}
	for (const unsigned controls : {mode, mode | _MM_ROUND_DOWN, mode | _MM_FLUSH_ZERO_MASK}) {
		for (float scale : {1.0f, 0.317f, -0.5f}) {
			for (const bool sparse : {false, true}) {
				TestRawPivot live[18], expected[18];
				for (int i = 0; i < 18; ++i) {
					auto &pivot = live[i];
					pivot.Parent = &live[i / 2];
					pivot.Transform = Matrix3D(true);
					pivot.Transform[0].Set(-0.0f, -1.0f, -0.0f, -0.0f);
					pivot.BaseTransform = Matrix3D(true);
					pivot.BaseTransform[0].Set(-0.9f, 0.05f, -0.01f, i == 1 ? tiny : i * 0.125f);
					pivot.BaseTransform[1].W = -0.0f;
					pivot.IsVisible = i % 2 != 0;
					pivot.Captured = i == 3 || i == 16;
					expected[i] = pivot;
					expected[i].Parent = &expected[i / 2];
				}
				const unsigned long long changed = sparse ? 0x1debaull : AppliedTreePose::All;
				_mm_setcsr(controls | _MM_EXCEPT_DIV_ZERO);
				for (int i = 1; i < 18; ++i) {
					if (!(changed & (1ull << i))) continue;
					auto &p = expected[i];
					if (i < 16) {
						ApplySample(p.Parent->Transform, p.BaseTransform, samples[i], scale, p.Transform);
						p.IsVisible = samples[i].Visible;
					} else MultiplyPose(p.Parent->Transform, p.BaseTransform, p.Transform);
					if (p.Captured) { p.Capture_Update(); p.IsVisible = true; }
				}
				const auto status = _mm_getcsr();
				_mm_setcsr(controls | _MM_EXCEPT_DIV_ZERO);
				if (sparse) ApplyRawPose<true>(live, 18, scale, samples, 16, changed);
				else ApplyRawPose(live, 18, scale, samples, 16);
				result |= check(_mm_getcsr() == status, "dense and sparse row application preserve MXCSR");
				for (int i = 0; i < 18; ++i)
					result |= check(live[i].IsVisible == expected[i].IsVisible &&
						!memcmp(&live[i].Transform, &expected[i].Transform, sizeof(Matrix3D)),
						"shared translation preserves world rows, capture and unanimated visibility");
			}
		}
	}
	_mm_setcsr(saved);
	return result;
}

int poseHintParity()
{
	using Table = rts::render::PlayerVisitTable;
	using Capture = Table::Capture;
	using Address = std::uintptr_t;
	const bool enabled = nativeSettingExpected("RTS_VISIT_STREAM") &&
		rts::performance::IsOne(std::getenv("RTS_POSE_HINT"));
	int result = check(rts::render::PlayerPoseHintsEnabled() == enabled, "pose hints require both options");
	result |= check(rts::render::PlayerHintReuseEnabled() ==
		(rts::performance::UseNativeDefaults() && nativeSettingExpected("RTS_VISIT_STREAM") &&
			nativeSettingExpected("RTS_SCENE_HINT_REUSE")),
		"prefetch reuse respects its title default and requires player visits");
	auto table = std::make_unique<Table>();
	struct Tree {
		mutable int reads = 0;
		int count = 1;
		Matrix3D root;
		int Num_Pivots() const { return count; }
		const Matrix3D &Get_Transform(int) const { ++reads; return root; }
	} tree;
	// Intercept the hints. Future actors and their field addresses have no
	// backing storage, even when a nested visit replaces an active actor.
	const auto address = [](Address n) { return reinterpret_cast<const void *>(n); };
	const auto *a = address(0x1000), *b = address(0x2000), *collision = address((Address(1) << 36) + 0x1000);
	table->remember(a, address(0x3000), address(0x4000), nullptr);
	table->remember(b, address(0x5000), address(0x6000), nullptr);
	{
		Capture outer(*table, a, 4);
		result |= check(Capture::priorHints(a) == 4 && !Capture::priorHints(b),
			"only the predicted top-level actor can skip CPU hints");
		Capture::pose(b, address(0x2001), address(0x2002), &tree);
		{
			Capture inner(*table, b);
			result |= check(!Capture::priorHints(a) && !Capture::priorHints(b), "nested capture starts cold");
			Capture::pose(b, address(0x7000), address(0x8000), &tree);
		}
		result |= check(Capture::priorHints(a) == 4, "nested capture restores the previous prediction");
		Capture::pose(a, address(0x9000), address(0xa000), &tree);
		Capture::leaf(address(0xb000));
	}
	const int reads = tree.reads;
	result |= check(!Capture::priorHints(a), "no prediction survives a capture");
	std::vector<Address> hints;
	const auto hint = [&](Address n) { hints.push_back(n); };
	result |= check(table->prepare(a, hint) == 1 && hints.size() == (enabled ? 15u : 8u) &&
		(!enabled || (hints[4] == 0x9000 && hints[5] == 0xa000 && hints[7] == reinterpret_cast<Address>(&tree) &&
			hints[9] == reinterpret_cast<Address>(&tree.root) && hints[11] == 0xb000)),
		"nested visit resumes outer pose hints");
	hints.clear();
	result |= check(!table->prepare(b, hint) && hints.size() == (enabled ? 11u : 4u) &&
		(!enabled || hints[4] == 0x7000) && tree.reads == reads && reads == (enabled ? 2 : 0),
		"predictions are integer addresses only and retain the original leaf count");
	{
		Capture visit(*table, a, 2);
		table->remember(collision, address(0x3000), address(0x4000), nullptr);
		result |= check(!Capture::priorHints(a), "a collision withdraws previous hints");
		Capture::pose(a, address(0x9000), address(0xa000), &tree);
	}
	hints.clear();
	result |= check(!table->prepare(collision, hint) && hints.size() == 4 && tree.reads == reads,
		"a displaced capture cannot record a pose for another actor");
	tree.count = 0;
	{
		Capture empty(*table, b);
		Capture::pose(b, address(0x7000), address(0x8000), &tree);
	}
	hints.clear();
	result |= check(!table->prepare(b, hint) && hints.size() == 4 && tree.reads == reads,
		"an empty tree drops the prediction without fetching a root");
	return result;
}
#endif

int sparseBasePoseParity()
{
	using namespace rts::animation;
	const unsigned saved = _mm_getcsr();
	int result = 0;
	for (unsigned rounding : {_MM_ROUND_NEAREST, _MM_ROUND_DOWN, _MM_ROUND_UP, _MM_ROUND_TOWARD_ZERO}) {
		_mm_setcsr(((saved | _MM_MASK_MASK) & ~_MM_ROUND_MASK) | rounding);
		AppliedTreePose pose;
		TestRawPivot actual[63], reference[63];
		for (int i = 0; i < 63; ++i) {
			auto &pivot = actual[i];
			pivot.Parent = &actual[i / 2];
			pivot.Transform = Matrix3D(true);
			pivot.Transform[0].W = -0.0f;
			pivot.BaseTransform[0].Set(0.873f, -0.193f, 0.0f, -0.0f);
			pivot.BaseTransform[1].Set(0.143f, 0.7f, -0.0f, i * 1.73f);
			pivot.BaseTransform[2].Set(-0.0f, 0.0f, 1.0f, -1.13f);
			pivot.IsVisible = true;
			pivot.Captured = false;
			reference[i] = pivot;
			reference[i].Parent = &reference[i / 2];
		}
		const Matrix3D root = actual[0].Transform;
		for (int bone : {0, 3, 3, 62, 62, 1, 1, 31, 31, 3}) {
			unsigned long long expected = 0;
			if (bone) {
				pose.ControlChanged(bone);
				actual[bone].Captured = reference[bone].Captured = !actual[bone].Captured;
			}
			for (int i = 1; i < 63; ++i) {
				auto &pivot = reference[i];
				Matrix3D::Multiply(pivot.Parent->Transform, pivot.BaseTransform, &pivot.Transform);
				if (pivot.Captured) pivot.Capture_Update();
				for (int p = i; p; p /= 2)
					if (p == bone) expected |= 1ull << i;
			}
			const auto pending = pose.Pending(nullptr, 0, root, actual[0].Transform);
			result |= check(pending == (bone ? expected : AppliedTreePose::All),
				"the same controls can change repeatedly and the last eligible leaf is included");
			pose.Invalidate();
			ApplyRawPose<true>(actual, 63, 1.0f, nullptr, 0, pending);
			pose.Record(nullptr, 0, actual, 63, pending);
			for (int i = 0; i < 63; ++i)
				result |= check(actual[i].IsVisible && !memcmp(&actual[i].Transform,
					&reference[i].Transform, sizeof(Matrix3D)),
					"ordered sparse writes and packed base products match the full scalar tree bitwise");
		}
	}
	_mm_setcsr(saved);
	return result;
}

#if defined(RTS_HAS_POSE_WIDE)
int baseWalkParity()
{
	using namespace rts::animation;
	PivotClass pivots[64];
	int result = 0;
	for (int count : {1, 4, 5, 8, 9, 10, 63, 64}) {
		for (auto changed : {0ull, 2ull, AppliedTreePose::AllChildren, AppliedTreePose::All}) {
			const auto start = reinterpret_cast<std::uintptr_t>(&pivots[1].Parent);
			const auto end = reinterpret_cast<std::uintptr_t>(&pivots[count < 9 ? count - 1 : 8].IsVisible);
			unsigned seen = 0;
			const auto hints = HintBaseWalk(pivots, count, changed, [&](std::uintptr_t address) {
				result |= check(address >= start && address <= end && (address >> 6) == (start >> 6) + seen,
					"base walk visits each line exactly once in the live prefix");
				++seen;
			});
			const bool full = count >= 5 && count < 64 && changed == AppliedTreePose::All;
			result |= check(hints == seen && hints == (full ? (end >> 6) - (start >> 6) + 1 : 0),
				"base walk declines sparse, unchanged, small and parallel trees");
		}
	}
	return result;
}

int translatedBaseParity()
{
	using namespace rts::animation;
	const bool enabled = rts::performance::PoseEqualEnabled();
	const unsigned saved = _mm_getcsr();
	constexpr int count = 63;
	constexpr auto children = (1ull << count) - 2;
	int result = 0;
	_mm_setcsr(_MM_MASK_MASK);
	Matrix3D parent(true), base(true), probe(true);
	parent.Set_Translation(Vector3(1.0f, -2.0f, 4.0f));
	base.Set_Translation(Vector3(8.0f, -4.0f, 2.0f));
	probe[0].Y = -17.0f;
	Matrix3D preserved = probe;
	preserved.Set_Translation(Vector3(9.0f, -6.0f, 6.0f));
	result |= check(TryBaseTranslation(parent, base, probe) && !memcmp(&probe, &preserved, sizeof(probe)),
		"the fourth-column writer updates only the three positions");
	base[2].W = std::bit_cast<float>(0x7fc01234u);
	result |= check(!TryBaseTranslation(parent, base, probe) && !memcmp(&probe, &preserved, sizeof(probe)),
		"exceptional positions decline before any store");
	const auto full = [](PivotClass *tree, const Matrix3D &root) {
		tree[0].Transform = root;
		tree[0].IsVisible = true;
		for (int i = 1; i < count; ++i) {
			auto &p = tree[i];
			MultiplyPose(p.Parent->Transform, p.BaseTransform, p.Transform);
			p.IsVisible = true;
			if (p.Is_Captured()) p.Capture_Update();
		}
	};
	for (unsigned rounding : {_MM_ROUND_NEAREST, _MM_ROUND_DOWN, _MM_ROUND_UP, _MM_ROUND_TOWARD_ZERO}) {
		for (unsigned flush : {0u, 0x40u, 0x8000u, 0x8040u}) {
			const auto mode = _MM_MASK_MASK | rounding | flush;
			_mm_setcsr(mode);
			PivotClass live[count], reference[count];
			for (auto *tree : {live, reference}) {
				for (int i = 1; i < count; ++i) {
					auto &p = tree[i];
					p.Parent = &tree[i / 2];
					p.BaseTransform[0].Set(0.873f, -0.193f, 0.0f, -0.0f);
					p.BaseTransform[1].Set(0.143f, 0.7f, -0.0f, i * 1.73f);
					p.BaseTransform[2].Set(-0.0f, 0.0f, 1.0f, i == 1 ? std::bit_cast<float>(1u) : -1.13f);
					p.IsCaptured = i == 2;
					p.WorldSpaceTranslation = i == 3;
					p.CapTransform[0].Set(-0.25f, 1.0f, -0.75f, 2.5f);
				}
			}
			AppliedTreePose pose;
			Matrix3D root(true);
			_mm_setcsr(mode | _MM_EXCEPT_DIV_ZERO);
			full(live, root);
			pose.Record(nullptr, 0, live, count);
			const unsigned initial = _mm_getcsr();
			unsigned long long reuse = ~0ull;
			result |= check(!pose.PendingBase(root, live[0].Transform, reuse) && !reuse,
				"unchanged base pose retains the exact hit");
			Matrix3D edited = root;
			edited[2].X = -0.0f;
			edited[0].W = 1.0f;
			result |= check(pose.PendingBase(edited, live[0].Transform, reuse) == AppliedTreePose::All && !reuse,
				"even a signed zero edit in the last basis row forces every column");
			edited[2].X = 0.0f;
			_mm_setcsr(initial ^ _MM_FLUSH_ZERO_MASK);
			result |= check(pose.PendingBase(edited, live[0].Transform, reuse) == AppliedTreePose::All && !reuse,
				"changed FP controls invalidate translation reuse");
			// A sparse leaf edit must retain the earlier basis flag requirement.
			pose.ControlChanged(count - 1);
			_mm_setcsr(mode);
			const auto leaf = pose.PendingBase(root, live[0].Transform, reuse);
			result |= check(leaf == (1ull << (count - 1)) && !reuse, "stationary root retains sparse edits");
			pose.InvalidateResult();
			ApplyRawPose<true>(live, count, 1.0f, nullptr, 0, leaf);
			pose.Record(nullptr, 0, live, count, leaf);
			result |= check(pose.PendingBase(edited, live[0].Transform, reuse) == AppliedTreePose::All && !reuse,
				"cleared sticky flags require full evaluation even after a sparse edit");
			_mm_setcsr(initial);
			for (int pass = 0; pass < 8; ++pass) {
				auto eligible = children;
				if (pass == 2 || pass == 3) {
					pose.ControlChanged(3);
					live[3].IsCaptured = reference[3].IsCaptured = pass == 2;
					for (int i = 3; i < count; ++i)
						for (int ancestor = i; ancestor; ancestor /= 2)
							if (ancestor == 3) eligible &= ~(1ull << i);
				}
				root[0].W = pass == 0 ? -0.0f : pass * -10.375f;
				if (pass == 5) root[0].W = std::bit_cast<float>(0x7f800000u);
				if (pass == 6) root[0].W = std::bit_cast<float>(0x7f800123u);
				const auto before = _mm_getcsr();
				const auto prior = pose.ResultId();
				const auto pending = pose.PendingBase(root, live[0].Transform, reuse);
				result |= check(pending == AppliedTreePose::All && reuse == (enabled ? eligible : 0) &&
					_mm_getcsr() == before, "translation identifies only clean subtrees without changing FP flags");
				pose.InvalidateResult();
				if (reuse) ApplyTranslatedBase(live, count, root, reuse);
				else full(live, root);
				const auto status = _mm_getcsr();
				pose.Record(nullptr, 0, live, count);
				_mm_setcsr(before);
				full(reference, root);
				result |= check(_mm_getcsr() == status && pose.ResultId() && pose.ResultId() != prior &&
					pose.ChangesSince(prior) == AppliedTreePose::All, "moved roots publish full results with identical flags");
				for (int i = 0; i < count; ++i)
					result |= check(live[i].IsVisible == reference[i].IsVisible &&
						!memcmp(&live[i].Transform, &reference[i].Transform, sizeof(Matrix3D)),
						"translated positions, controls and unchanged basis match full evaluation");
			}
			root[0].W = 5.0f;
			pose.Invalidate();
			result |= check(pose.PendingBase(root, live[0].Transform, reuse) == AppliedTreePose::All && !reuse,
				"scale and layout edits revoke translation reuse");
			RawPoseSource source;
			source.Loaded();
			pose.Record(&source, 0.0f, live, count);
			result |= check(pose.PendingBase(root, live[0].Transform, reuse) == AppliedTreePose::All && !reuse,
				"an animated result at frame zero cannot supply a base pose");
		}
	}
	_mm_setcsr(saved);
	return result;
}
#endif

int appliedPoseParity()
{
	using namespace rts::animation;
	const unsigned saved = _mm_getcsr();
	const unsigned mode = (saved | _MM_MASK_MASK) & ~_MM_ROUND_MASK;
	_mm_setcsr(mode);
	int result = 0;
#if defined(RTS_HAS_POSE_WIDE)
	result |= baseWalkParity();
	result |= translatedBaseParity();
#endif
	AppliedTreePose last;
	RawPoseSource source;
	source.Loaded();
	TestRawClip clip;
	TestRawPivot actual[12], reference[12];
	for (int i = 0; i < 12; ++i) {
		actual[i].Parent = &actual[i / 2];
		actual[i].BaseTransform = Matrix3D(true);
		actual[i].BaseTransform.Set_Translation(Vector3(-0.35f, i * 0.297f, 1.414f));
		actual[i].Transform = Matrix3D(true);
		actual[i].Captured = i == 3;
		actual[i].IsVisible = (i % 2) == 0;
		reference[i] = actual[i];
		reference[i].Parent = &reference[i / 2];
	}

	// Exercise repeated updates on a partial clip. Compare all descendants,
	// including retained visibility beyond the clip, with forced evaluation.
	Matrix3D root(true);
	float scale = 1.0f;
	float frame = 2.25f;
	for (int pass = 0; pass < 14; ++pass) {
		switch (pass) {
			case 2: root[2].W = -0.0f; break;
			case 4: frame = 2.2500002384185791015625f; break; // next binary32
			case 6: actual[3].Captured = reference[3].Captured = false; last.ControlChanged(3); break;
			case 8: scale = 1.017f; last.Invalidate(); break;
			case 10: source.Loaded(); clip.Offset = -5.01f; break;
			case 12: _mm_setcsr(mode | _MM_ROUND_DOWN); break;
		}
		const bool hit = last.Matches(&source, frame, root, actual[0].Transform);
		result |= check(hit == (pass % 2 != 0), "applied pose exact repeated update");
		const RawPoseSample *samples = SampleRawPose(clip, source, 9, frame);
		if (!samples) {
			result |= check(false, "expected raw samples for applied pose");
			break;
		}
		if (!hit) {
			const auto changed = last.Pending(&source, frame, root, actual[0].Transform);
			const auto subtree = (1ull << 3) | (1ull << 6) | (1ull << 7);
			const auto previous = last.ResultId();
			result |= check(changed == (pass == 6 ? subtree :
				pass == 4 ? AppliedTreePose::AllChildren : AppliedTreePose::All),
				"a phase change keeps only the exact root and evaluates every child");
			last.Invalidate();
			actual[0].Transform = root;
			if (changed == AppliedTreePose::All || changed == AppliedTreePose::AllChildren)
				ApplyRawPose(actual, 12, scale, samples, 9);
			else ApplyRawPose<true>(actual, 12, scale, samples, 9, changed);
			last.Record(&source, frame, actual, 12, changed);
			if (pass == 4)
				result |= check(previous && last.ResultId() && last.ResultId() != previous &&
					last.ChangesSince(previous) == AppliedTreePose::AllChildren,
					"constant root cannot hide a changed pose from skinning");
		}
		reference[0].Transform = root;
		ApplyRawPose(reference, 12, scale, samples, 9);
		for (int i = 0; i < 12; ++i)
			result |= check(reference[i].IsVisible == actual[i].IsVisible &&
				!memcmp(&reference[i].Transform, &actual[i].Transform, sizeof(Matrix3D)),
				"applied pose preserves transform and visibility bytes");
	}
	source.Invalidate();
	result |= check(!last.Matches(&source, frame, root, root), "escaped channels reject an applied pose");
	last.Record(nullptr, 0, actual, 12);
	result |= check(last.Matches(nullptr, 0, root, root) &&
		!last.Matches(&source, 0, root, root), "base pose is distinct from disabled raw clip");
	auto base = [](TestRawPivot *pivots) {
		for (int i = 1; i < 12; ++i) {
			MultiplyPose(pivots[i].Parent->Transform, pivots[i].BaseTransform, pivots[i].Transform);
			pivots[i].IsVisible = true;
			if (pivots[i].Is_Captured()) pivots[i].Capture_Update();
		}
	};
	base(actual);
	last.Record(nullptr, 0, actual, 12);
	const auto prior = last.ResultId();
	for (int i : {3, 5, 6}) {
		actual[i].Captured = reference[i].Captured = true;
		last.ControlChanged(i);
	}
	const auto changed = last.Pending(nullptr, 0, root, actual[0].Transform);
	result |= check(!last.ResultId() && last.ChangesSince(prior) == AppliedTreePose::All &&
		changed == ((1ull << 3) | (1ull << 5) | (1ull << 6) | (1ull << 7) | (1ull << 10) | (1ull << 11)),
		"overlapping controlled subtrees invalidate the skin key and include every descendant");
	Matrix3D moved = root;
	moved[2].W = 0.0f;
	result |= check(last.Pending(nullptr, 0, moved, actual[0].Transform) == AppliedTreePose::All,
		"signed zero root change forces full evaluation even with pending control edits");
	last.Invalidate();
	ApplyRawPose<true>(actual, 12, scale, nullptr, 0, changed);
	last.Record(nullptr, 0, actual, 12, changed);
	base(reference);
	for (int i = 1; i < 12; ++i)
		result |= check(actual[i].IsVisible &&
			!memcmp(&actual[i].Transform, &reference[i].Transform, sizeof(Matrix3D)),
			"partial base update matches full evaluation of a branched hierarchy");
	result |= check(last.ResultId() && last.ResultId() != prior && last.ChangesSince(prior) == changed &&
		last.ChangesSince(0) == AppliedTreePose::All, "only the immediate predecessor can apply the delta");
	last.ControlChanged(0);
	result |= check(last.Pending(nullptr, 0, root, root) == AppliedTreePose::All,
		"root controls require full evaluation");
	last.Record(nullptr, 0, actual, 12);
	result |= check(last.ChangesSince(prior) == AppliedTreePose::All, "full publication drops the old delta");
	AppliedTreePose single;
	single.Record(nullptr, 0, actual, 1);
	result |= check(single.ResultId() && single.Matches(nullptr, 0, root, root) &&
		!single.Matches(nullptr, 0, moved, root), "a lone base pivot can reuse only the exact root");
	single.ControlChanged(0);
	result |= check(!single.ResultId(), "a root control withdraws a lone pivot publication");
	AppliedTreePose unordered;
	actual[2].Parent = &actual[5];
	unordered.Record(nullptr, 0, actual, 12);
	result |= check(!unordered.Matches(nullptr, 0, root, root), "forward dependencies bypass pose reuse");
	_mm_setcsr(mode & ~(_MM_MASK_INVALID | _MM_EXCEPT_MASK));
	last.Record(nullptr, 0, actual, 12);
	result |= check(!last.Matches(nullptr, 0, root, root), "unmasked exceptions bypass pose reuse");
	_mm_setcsr(saved);
	return result;
}

int skinDiscardTailParity()
{
	const unsigned capacity = 65535;
	std::vector<VertexFormatXYZNDUV2> page(capacity + 2), expected(capacity + 2);
	const size_t bytes = page.size() * sizeof(page[0]);
	int result = 0;
	for (unsigned completed : {0u, 1u, 317u, capacity - 1, capacity}) {
		for (unsigned mode = 0; mode < 3; ++mode) {
			// Disabled (sorted / NO_OVERWRITE), explicit commit and early
			// unwind all start with stale staging and guard vertices.
			memset(page.data(), 0xa5, bytes);
			memset(expected.data(), 0xa5, bytes);
			if (mode) memset(expected.data() + 1, 0, capacity * sizeof(page[0]));
			memset(expected.data() + 1, 0x37, completed * sizeof(page[0]));
			unsigned written = 0;
			{
				rts::render::SkinDiscardTail tail(page.data() + 1, mode ? capacity : 0, written);
				memset(page.data() + 1, 0x37, completed * sizeof(page[0]));
				written = completed;
				if (mode == 1) {
					tail.Finish();
					result |= check(!memcmp(page.data(), expected.data(), bytes),
						"discard suffix must be clear before explicit commit");
					// The destructor must not touch released staging.
					page[capacity].diffuse = expected[capacity].diffuse = 0x12345678u;
					written = 0;
				}
			}
			result |= check(!memcmp(page.data(), expected.data(), bytes),
				"discard clears only the unwritten tail and leaves seeded locks untouched");
		}
	}
	return result;
}

int packedSkinParity()
{
	struct TestTree {
		Matrix3D transforms[3];
		const Matrix3D &Get_Transform(int bone) const { return transforms[bone]; }
	} tree;
	for (int i = 0; i < 3; ++i) {
		tree.transforms[i][0].Set(0.77f, 0.13f, 0.317f, -0.0f);
		tree.transforms[i][1].Set(-0.317f, 0.95f, -0.17f, 163.125f + i);
		tree.transforms[i][2].Set(0.03f, -0.91f, i - 1.3f, -17.3333f);
	}
	const int capacity = 1032;
	Vector3 positions[capacity], normals[capacity], loc[capacity], norm[capacity];
	Vector2 uv[capacity];
	unsigned short links[capacity];
	unsigned colors[capacity];
	VertexFormatXYZNDUV2 expected[capacity], actual[capacity];
	for (int i = 0; i < capacity; ++i) {
		positions[i].Set((i - 373) * 0.0773f, (i % 101) * -1.005f, (i % 43) * 0.091f);
		normals[i].Set(-0.0f, i % 7 ? 0.5f : -0.0f, (i % 13) * -0.0413f);
		uv[i] = Vector2(i * 0.071f, -0.0f);
		colors[i] = 0xff123456u ^ (i * 123457u);
		links[i] = static_cast<unsigned short>(i < 20 ? i % 3 : (i / 19) % 3);
	}
	// The fourth normal lane is a duplicate of NZ. It must never leak
	// into diffuse, and both UV layouts must preserve raw payload bits.
	const unsigned payload = 0x7fc12345u;
	memcpy(&normals[7].Z, &payload, sizeof(payload));
	memcpy(&uv[1].X, &payload, sizeof(payload));
	colors[0] = 0x80000000u;
	const unsigned saved = _mm_getcsr();
	int result = 0;
	for (unsigned rounding : {_MM_ROUND_NEAREST, _MM_ROUND_DOWN, _MM_ROUND_UP, _MM_ROUND_TOWARD_ZERO}) {
		_mm_setcsr(((saved | _MM_MASK_MASK) & ~_MM_ROUND_MASK) | rounding);
		for (int count : {1, 3, 17, 19, 20, 21, 38, 39, 65, 255, 1023}) {
			for (int start = 1; start <= 4; ++start) {
				for (int i = 0; i < count;) {
					const unsigned short bone = links[i];
					int end = i + 1;
					while (end < count && links[end] == bone) ++end;
					VectorProcessorClass::Transform_Skin(loc + i, norm + i, positions + start + i,
						normals + start + i + 1, tree.Get_Transform(bone), end - i);
					i = end;
				}
				for (unsigned mask = 0; mask < 8; ++mask) {
					const rts::render::SkinInputs src = {positions + start, normals + start + 1, links,
						mask & 1 ? uv : nullptr, mask & 2 ? uv + 1 : nullptr, mask & 4 ? colors : nullptr};
					memset(actual, 0xa5, sizeof(actual));
					memset(expected, 0xa5, sizeof(expected));
					for (int i = 0; i < count; ++i) {
						expected[start + i] = {loc[i].X, loc[i].Y, loc[i].Z, norm[i].X, norm[i].Y, norm[i].Z,
							src.Diffuse ? colors[i] : 0u, src.UV0 ? uv[i][0] : 0.0f, src.UV0 ? uv[i][1] : 0.0f,
							src.UV1 ? uv[i+1][0] : 0.0f, src.UV1 ? uv[i+1][1] : 0.0f};
					}
					if (!rts::render::TryPackSerialSkin(tree, src, count, actual + start) ||
						memcmp(expected, actual, sizeof(actual))) {
						fprintf(stderr, "FAIL: packed skin bytes differ for offset %d count %d mask %u mode %u\n",
							start, count, mask, rounding);
						_mm_setcsr(saved);
						return 1;
					}
				}
			}
		}
	}
	rts::render::SkinInputs src = {positions, normals, links, uv, nullptr, nullptr};
	_mm_setcsr((saved | _MM_MASK_MASK) & ~(_MM_MASK_INVALID | _MM_EXCEPT_MASK));
	const bool unmasked = rts::render::TryPackSerialSkin(tree, src, 1, actual);
	_mm_setcsr(saved);
	result |= check(!unmasked && !rts::render::TryPackSerialSkin(tree, src, 1024, actual),
		"unmasked exceptions and parallel-size skins retain their original path");
	src.Normals = nullptr;
	result |= check(!rts::render::TryPackSerialSkin(tree, src, 1, actual) &&
		!memcmp(expected, actual, sizeof(actual)), "declined skin submissions leave all output untouched");
	return result;
}

#if defined(RTS_HAS_SKIN_STREAM)
int skinAheadParity()
{
	using namespace rts::render;
	int result = check(!NativeSkinAhead::Current(), "no skin worker outside the native title");
	rts::performance::UseNativeDefaults() = true;
	const bool requested = rts::performance::IsOne(std::getenv("RTS_SKIN_AHEAD"));
	auto *session = NativeSkinAhead::Current();
	result |= check(bool(session) == (requested && SkinStreamSupported(SkinStreamCPU{})),
		"skin worker requires both the exact option and AVX2 support");
	if (!session || result) return result;
	const unsigned saved = _mm_getcsr();
	const unsigned mode = _MM_MASK_MASK | _MM_ROUND_DOWN;
	_mm_setcsr(mode);
	struct Palette {
		Matrix3D bones[4];
		int Num_Pivots() const { return 4; }
		const Matrix3D &Get_Transform(int index) const { return bones[index]; }
	} tree;
	for (int i = 0; i < 4; ++i) {
		tree.bones[i].Make_Identity();
		tree.bones[i][1].W = 101.875f * i;
		tree.bones[i][2].X = 0.95f;
	}
	constexpr int n = 257;
	Vector3 positions[n], normals[n];
	Vector2 uv[n];
	unsigned short links[n];
	VertexFormatXYZNDUV2 actual[n + 2], expected[n + 2];
	for (int i = 0; i < n; ++i) {
		positions[i].Set(i * 0.009f, i * 0.13f, -0.0f);
		normals[i].Set(-0.0f, i * 1.e-38f, 0.76f);
		uv[i] = Vector2(-0.0f, i * 0.03f);
		links[i] = static_cast<unsigned short>(i % 4);
	}
	const SkinInputs src{positions, normals, links, uv, nullptr, nullptr};
	const auto gather = [&](NativeSkinAhead &state) {
		for (unsigned i = 1; i <= 16; ++i) state.Gather(tree, i, src, n);
	};
	const auto consume = [&](unsigned id) { return session->Copy(tree, id, src, n, actual + 1); };
	auto &jobs = rts::JobSystem::instance();
	auto config = rts::JobSystem::startupConfig();
	config.workerCount = 1;
	if (!jobs.start(config)) {
		_mm_setcsr(saved);
		return check(false, "start independent skin worker");
	}
	memset(expected, 0x5a, sizeof(expected));
	memset(actual, 0x5a, sizeof(actual));
#if defined(RTS_BUILD_CORE_EXTRAS)
	for (unsigned fault : {4u, 5u, 6u}) {
		gather(*session);
		rts_job_system_set_test_fault(fault, 1);
		NativeSkinAhead::Flush scope(session);
		rts_job_system_set_test_fault(0, 0);
		result |= check(!consume(1), "rejected admission cannot publish a skin");
	}
#endif
	{
		session->Gather(tree, 1, src, n);
		NativeSkinAhead::Flush scope(session);
		result |= check(!consume(1), "undersized skin page stays local");
	}
	Vector3 bad[n];
	memcpy(bad, positions, sizeof(bad));
	const unsigned nanBits = 0x7fc00451u;
	memcpy(&bad[n - 1].X, &nanBits, sizeof(nanBits));
	auto badSource = src;
	badSource.Positions = bad;
	session->Gather(tree, 17, badSource, n);
	gather(*session);
	{
		NativeSkinAhead::Flush scope(session);
		_mm_setcsr(mode | _MM_EXCEPT_UNDERFLOW);
		PackSerialSkin<true>(tree, src, n, expected + 1);
		const unsigned reference = _mm_getcsr();
		_mm_setcsr(mode | _MM_EXCEPT_UNDERFLOW);
		const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
		bool ready = false;
		while (!(ready = consume(16)) && std::chrono::steady_clock::now() < until) std::this_thread::yield();
		_mm_setcsr(mode | _MM_EXCEPT_UNDERFLOW);
		result |= check(ready && consume(16) && !memcmp(expected, actual, sizeof(actual)) && _mm_getcsr() == reference,
			"worker bytes, guards and sticky exceptions match live serial output");
		{
			NativeSkinAhead::Flush nested(session);
			result |= check(!consume(1), "a nested flush has no access to the outer result");
		}
		result |= check(consume(1) && !consume(513), "outer page resumes and slot collisions cannot alias poses");
		memset(actual, 0x5a, sizeof(actual));
		memset(expected, 0x5a, sizeof(expected));
		_mm_setcsr(mode | _MM_EXCEPT_DIV_ZERO);
		result |= check(!session->Copy(tree, 17, badSource, n, actual + 1),
			"a speculative NaN declines for an exact serial replay");
		tree.bones[3][0].W = 3.0f;
		result |= check(!consume(1), "a later control changes the palette");
		tree.bones[3][0].W = 0.0f;
		links[n - 1] = 4;
		result |= check(!consume(1), "a changed last link cannot use the old output");
		links[n - 1] = 0;
		uv[0].X = 0.0f;
		result |= check(!consume(1), "even a UV zero sign edit declines");
		uv[0].X = -0.0f;
		normals[n - 1].Z = 1.0f;
		result |= check(!consume(1), "changed last normal declines");
		normals[n - 1].Z = 0.76f;
		positions[0].Z = 0.0f;
		result |= check(!consume(1) && _mm_getcsr() == (mode | _MM_EXCEPT_DIV_ZERO),
			"changed position declines without contributing speculative exceptions");
		positions[0].Z = -0.0f;
		_mm_setcsr(_MM_MASK_MASK);
		result |= check(!consume(1) && !memcmp(expected, actual, sizeof(actual)),
			"changed FP controls and all proof misses preserve the whole destination");
	}
	result |= check(!consume(1), "results expire at the flush boundary");
	struct Blocker final : rts::Job {
		std::atomic<bool> &Release;
		explicit Blocker(std::atomic<bool> &release) : Release(release) {}
		void execute(rts::JobContext &context) override {
			while (!Release.load() && !context.isCancellationRequested()) std::this_thread::yield();
		}
	};
	std::atomic<bool> release{false};
	auto group = jobs.createGroup();
	std::unique_ptr<Blocker> block(new Blocker(release));
	const auto held = jobs.trySubmit(block.get(), rts::JOB_PRIORITY_FRAME_CRITICAL, group);
	if (held.isValid()) {
		block.release();
		NativeSkinAhead temporary;
		gather(temporary);
		NativeSkinAhead::Flush scope(&temporary);
		result |= check(!temporary.Copy(tree, 1, src, n, actual + 1),
			"a stalled worker never blocks consumption or borrows the producer lock");
	} else result |= check(false, "admit the skin worker delay fixture");
	release.store(true);
	jobs.shutdown();
	_mm_setcsr(saved);
	return result;
}

int skinGroupLayoutParity(bool avx2)
{
	using namespace rts::render;
	std::unique_ptr<SkinGroupCache> cache(new (std::nothrow) SkinGroupCache(avx2));
	if (!cache) return check(false, "skin group fixture storage");
	Vector3 position[1027], normal[1027];
	for (int i = 0; i < 1027; ++i) {
		position[i].Set(i * 0.25f, i * -0.125f, -0.0f);
		normal[i].Set(-0.0f, 0.0f, i * -0.5f);
	}
	const SkinInputs src{position, normal, nullptr, nullptr, nullptr, nullptr};
	bool hit = false;
	unsigned long long source = ~0ull;
	const auto matches = [&](bool expectedHit, bool expectedBound = true) {
		const auto previous = source;
		bool bounded = !expectedBound;
		const auto *packed = cache->Acquire(src, 24, hit, &source, &bounded);
		if (bounded != expectedBound) return false;
		if (!packed || hit != expectedHit || (previous == source) != hit) return false;
		for (int i = 0; i < 24; ++i) {
			const float components[] = {position[i].X, normal[i].X, position[i].Y,
				normal[i].Y, position[i].Z, normal[i].Z};
			if (memcmp(packed + i, components, sizeof(components))) return false;
		}
		return true;
	};
	int result = check(matches(false) && matches(true), "source bytes warm the axis pairs");
	normal[23].X = 0.0f;
	result |= check(matches(false) && matches(true), "a signed zero edit to the last normal invalidates the layout");
	position[0].Z = std::bit_cast<float>(0x7fc12345u);
	result |= check(matches(false, false) && matches(true, false), "a new position payload rebuilds exact input bits");
	const SkinInputs other{position + 4, normal + 4, nullptr, nullptr, nullptr, nullptr};
	for (int i = 0; i < 10; ++i) {
		position[1026].X += 1.0f;
		bool bounded = false;
		result |= check(cache->Acquire(other, 1023, hit, nullptr, &bounded) && !hit && bounded,
			"finite ranges fill and wrap the storage with an independent bound");
	}
	result |= check(matches(false, false) && matches(true, false),
		"wrapped ranges must rebuild bytes and magnitude bounds before reuse");
	// Eight consecutive warm-up observations, then one exact hit, one
	// translated hit, one rotation miss and three different bindings.
	SkinBindingSamples samples;
	Matrix3D matrix;
	matrix.Make_Identity();
	const Matrix3D *bones[64] = {};
	bones[0] = bones[63] = &matrix;
	unsigned short links[24] = {};
	links[23] = 63;
	for (unsigned i = 0; i <= 8; ++i) samples.Observe(i, source, 1, links, 24, bones);
	matrix[1].W = 1.0f;
	samples.Observe(9, source, 1, links, 24, bones);
	matrix[1].X = -0.0f;
	samples.Observe(10, source, 1, links, 24, bones);
	links[23] = 0;
	samples.Observe(11, source, 1, links, 24, bones);
	samples.Observe(12, source, 2, links, 24, bones);
	samples.Observe(13, source + 1, 1, links, 24, bones);
	samples.Observe(32, source, 1, links, 24, bones);
	result |= check(samples.Vertices == 144 && samples.Bindings == 72 &&
		samples.Bases == 48 && samples.Transforms == 24, "sampled bindings, linear rows and transforms");

	SkinRunCache runs;
	unsigned short binding[1024];
	for (int i = 0; i < 1024; ++i) binding[i] = static_cast<unsigned short>((i / 4) % 64);
	const auto checkRuns = [&](int count, int expected, bool warm) {
		const auto *plan = runs.Acquire(binding, count, hit);
		if (hit != warm) return false;
		if (!plan) return expected == 0;
		if (plan->Count != expected) return false;
		int i = 0;
		for (int r = 0; r < plan->Count; ++r) {
			const auto &range = plan->Ranges[r];
			if (range.End <= i || range.End > count) return false;
			while (i < range.End) if (binding[i++] != range.Bone) return false;
		}
		return i == count;
	};
	result |= check(checkRuns(256, 64, false) && checkRuns(256, 64, true), "64 ordered skin runs fit exactly");
	result |= check(checkRuns(260, 0, false) && checkRuns(260, 0, true), "a 65th run retains the grouped fallback");
	binding[23] = 0;
	result |= check(checkRuns(24, 0, false) && checkRuns(24, 0, true), "short fragmented runs keep the ordinary writer");
	for (int i = 0; i < 1023; ++i) binding[i] = 63;
	result |= check(checkRuns(1023, 1, false) && checkRuns(1023, 1, true), "one long run ends at the last vertex");
	binding[512] = 0;
	result |= check(checkRuns(1023, 3, false) && checkRuns(1023, 3, true), "a live middle edit splits a warm run twice");
	result |= check(!runs.Acquire(nullptr, 24, hit) && !runs.Acquire(binding, 23, hit) &&
		!runs.Acquire(binding, 1024, hit), "run layout rejects missing or out-of-scope ranges");
	return result;
}

int poseEqualBounds(bool avx2)
{
	using rts::render::EqualSkinSourcesAVX2;
	SYSTEM_INFO info{};
	GetSystemInfo(&info);
	const size_t page = info.dwPageSize;
	constexpr size_t largest = 1023 * sizeof(Vector3);
	const size_t span = ((largest + page - 1) / page) * page;
	// Reserve [guard][a][guard][b][guard] and commit only the two inputs.
	struct Reservation {
		unsigned char *base;
		~Reservation() { if (base) VirtualFree(base, 0, MEM_RELEASE); }
	} memory{static_cast<unsigned char *>(VirtualAlloc(nullptr, 2 * span + 3 * page, MEM_RESERVE, PAGE_NOACCESS))};
	if (!memory.base) return check(false, "reserve comparison guards");
	auto *a = memory.base + page;
	auto *b = a + span + page;
	if (!VirtualAlloc(a, span, MEM_COMMIT, PAGE_READWRITE) || !VirtualAlloc(b, span, MEM_COMMIT, PAGE_READWRITE))
		return check(false, "commit comparison inputs");

	const auto trial = [&](unsigned char *x, unsigned char *y, size_t bytes) {
		if (bytes) {
			for (size_t i = 0; i < bytes; ++i) x[i] = static_cast<unsigned char>(37 * i + 29);
			const unsigned bits[] = {0x7f800001u, 0x7fc12345u, 0u, 0x80000000u};
			if (bytes >= sizeof(bits)) memcpy(x, bits, sizeof(bits));
			memcpy(y, x, bytes);
		}
		const auto agrees = [&] {
			const bool same = !bytes || !memcmp(x, y, bytes);
			if (bytes == 48 && rts::performance::EqualPose48SSE2(x, y) != same) return false;
			// Differing positions must short-circuit before reading any normal.
			return !avx2 || (EqualSkinSourcesAVX2(x, y, same ? x : memory.base, same ? y : a + span, bytes) == same &&
				EqualSkinSourcesAVX2(x, x, x, y, bytes) == same);
		};
		if (!agrees()) return false;
		for (size_t i = 0; i < bytes; ++i) {
			const unsigned char mask = i == 11 ? 0x80 : 1; // +0 to -0, or change a payload bit
			y[i] ^= mask;
			if (!agrees()) return false;
			y[i] ^= mask;
		}
		return true;
	};
	const unsigned saved = _mm_getcsr();
	const unsigned mode = _MM_MASK_MASK | _MM_ROUND_DOWN | _MM_EXCEPT_UNDERFLOW;
	_mm_setcsr(mode);
	bool ok = true;
	for (size_t n = 0; n <= 257 && ok; ++n)
		ok = trial(a, b + span - n, n) && trial(a + span - n, b, n);
	for (size_t i = 0; i < 32 && ok; ++i)
		for (size_t j = 0; j < 32 && ok; ++j)
			ok = trial(a + i, b + j, 48) && (!avx2 || trial(a + i, b + j, 25 * sizeof(Vector3)));
	if (avx2 && ok) ok = trial(a + span - largest, b + span - largest, largest);
	const unsigned after = _mm_getcsr();
	_mm_setcsr(saved);
	return check(ok, "unaligned and guard-bounded pose and skin equality matches memcmp at every byte") |
		check(mode == after, "integer comparisons preserve FP control and sticky flags");
}

int skinLinkParity()
{
	using rts::render::ValidSkinLinks;
	unsigned short zero = 0;
	int result = check(!ValidSkinLinks(nullptr, 1, 65536) &&
		!ValidSkinLinks(&zero, -1, 1) && !ValidSkinLinks(&zero, 0, 65536) &&
		!ValidSkinLinks(&zero, 1, 0) && !ValidSkinLinks(&zero, 1, -1),
		"empty link ranges and empty hierarchies fail closed");

	// Guard both ends, including unaligned, short and non-stream ranges.
	SYSTEM_INFO info{};
	GetSystemInfo(&info);
	const size_t page = info.dwPageSize;
	const size_t bytes = ((65535 * sizeof(unsigned short) + page - 1) / page) * page;
	auto *memory = static_cast<unsigned char *>(VirtualAlloc(nullptr, bytes + 2 * page,
		MEM_RESERVE, PAGE_NOACCESS));
	if (!memory || !VirtualAlloc(memory + page, bytes, MEM_COMMIT, PAGE_READWRITE)) {
		if (memory) VirtualFree(memory, 0, MEM_RELEASE);
		return check(false, "reserve guarded skin link range");
	}
	auto *start = reinterpret_cast<unsigned short *>(memory + page);
	auto *end = reinterpret_cast<unsigned short *>(memory + page + bytes);
	for (int pivots : {1, 2, 63, 64, 65, 32767, 32768, 32769, 65534, 65535, 65536, 65537}) {
		const auto highest = static_cast<unsigned short>(pivots >= 65536 ? 65535 : pivots - 1);
		const auto test = [&](int n, unsigned short *links) {
			for (int i = 0; i < n; ++i) links[i] = (i & 1) ? 0 : highest;
			result |= check(ValidSkinLinks(links, n, pivots), "highest unsigned skin link is legal");
			if (pivots >= 65536) return;
			const auto invalidate = [&](int i) {
				const auto original = links[i];
				links[i] = static_cast<unsigned short>(pivots);
				result |= check(!ValidSkinLinks(links, n, pivots), "first invalid pivot is rejected in every lane");
				links[i] = 65535;
				result |= check(!ValidSkinLinks(links, n, pivots), "unsigned high bit does not mask invalid links");
				links[i] = original;
			};
			if (n <= 65) {
				for (int i = 0; i < n; ++i) invalidate(i);
			} else {
				for (int i : {0, 7, 8, 15, 16, n / 2, n - 17, n - 9, n - 8, n - 1}) invalidate(i);
			}
		};
		for (int n = 1; n <= 65; ++n) {
			test(n, start);
			test(n, end - n);
		}
		for (int n : {127, 128, 129, 1023, 1024, 1025, 34000, 65535}) test(n, end - n);
	}
	VirtualFree(memory, 0, MEM_RELEASE);
	return result;
}

static int skinWindowParity()
{
	using rts::render::WarmNextSkin;
	struct Tree {
		unsigned long long pose = 1;
		int count = 64;
		Matrix3D bones[64];
		int Num_Pivots() const { return count; }
		unsigned long long Skin_Pose_Id() const { return pose; }
		const Matrix3D &Get_Transform(int index) const { return bones[index]; }
	} first, second;
	struct Parent {
		const Tree *tree = nullptr;
		virtual ~Parent() = default;
		virtual const Tree *Get_HTree() const { return tree; }
	};
	struct Hierarchy : Parent {};
	struct Custom : Hierarchy {
		mutable int calls = 0;
		const Tree *Get_HTree() const override { ++calls; return tree; }
	} custom;
	struct Skin {
		Skin *next = nullptr;
		Parent *owner = nullptr;
		bool plain = true;
		int hints = 0;
		Skin *Peek_Next_Visible_Skin() const { return next; }
		bool Is_Attached_Plain_Mesh() const { return plain && owner; }
		Parent *Get_Container() const { return owner; }
		void Prefetch_Native_Skin() { ++hints; }
	} a, b, c;
	Hierarchy root;
	root.tree = &first;
	custom.tree = &first;
	a.next = &b;
	b.next = &c;
	b.owner = &root;
	c.owner = &custom;
	const auto probe = [&](Skin *tail, const Tree *expected) {
		unsigned seen = 0;
		bool ordered = true;
		const auto count = WarmNextSkin<Hierarchy>(&a, tail, [&](const Matrix3D &matrix) {
			ordered &= expected && seen < 64 && &matrix == &expected->bones[seen];
			++seen;
		});
		return ordered && count == seen && seen == (expected ? unsigned(expected->count) : 0u);
	};
#if defined(_CPPRTTI) || defined(__cpp_rtti)
	int result = check(probe(&c, &first) && c.hints == 1 && !custom.calls,
		"skin window hints the published next pose and only embedded fields on the following mesh");
	result |= check(probe(&b, &first) && c.hints == 1 && probe(&a, nullptr) && probe(nullptr, nullptr),
		"skin window stops at the retained chain tail");
	b.plain = false;
	result |= check(probe(&b, nullptr), "custom mesh receives no transform hints");
	b.plain = true;
	b.owner = &custom;
	result |= check(probe(&b, nullptr) && !custom.calls, "custom hierarchy getter is never invoked early");
	b.owner = nullptr;
	result |= check(probe(&b, nullptr), "detached skin has no tree to warm");
	b.owner = &root;
	root.tree = nullptr;
	result |= check(probe(&b, nullptr), "missing tree does not reuse an earlier pose");
	root.tree = &second;
	second.pose = 0;
	result |= check(probe(&b, nullptr), "unpublished pose is never inspected");
	second.pose = 2;
	for (int count : {-1, 0, 65}) {
		second.count = count;
		result |= check(probe(&b, nullptr), "invalid pivot count declines before any hint");
	}
	second.count = 1;
	result |= check(probe(&b, &second), "replacement hierarchy is resolved on the live visit");

	using rts::render::SkinTreeSamples;
	std::unique_ptr<SkinTreeSamples> sample(new (std::nothrow) SkinTreeSamples);
	if (!sample) return 1;
	first.bones[0].Make_Identity();
	first.bones[63].Make_Identity();
	const Matrix3D *bones[64] = {};
	bones[0] = &first.bones[0];
	bones[63] = &first.bones[63];
	unsigned short links[24] = {};
	links[23] = 63;
	for (unsigned pose : {1u, 1u, 2u, 0u}) sample->Observe(0, pose, 7, 1, links, 24, bones);
	first.bones[63][0].Y = -0.0f;
	sample->Observe(0, 1, 7, 1, links, 24, bones);
	links[23] = 0;
	sample->Observe(0, 1, 7, 1, links, 24, bones);
	sample->Observe(0, 1, 7, 2, links, 24, bones);
	sample->Observe(0, 1, 8, 2, links, 24, bones);
	sample->Observe(1024, 1, 8, 2, links, 24, bones);
	sample->Observe(1, 1, 8, 2, links, 24, bones);
	result |= check(sample->Sampled == 216 && sample->Comparable == 96 && sample->SameBones == 95 &&
		sample->Full == 72 && sample->SamePose == 24 && sample->NoPose == 24,
		"tree samples separate repeated poses, changed controls, layouts, modes and slot collisions");
	return result;
#else
	return check(probe(&c, nullptr) && !c.hints, "skin window requires exact type checks");
#endif
}

int skinSpanAccounting()
{
	using namespace rts::render;
	using Probe = SkinSpanProbe;
	Probe page;
	page.Reset([]() -> long long { static long long ticks = 0; return ticks += 7; });
	auto cache = std::unique_ptr<SkinGroupCache>(new(std::nothrow) SkinGroupCache(false));
	if (!cache) return 1;
	Vector3 position[24], normal[24];
	for (int i = 0; i < 24; ++i) {
		position[i].Set(0, 1, 2);
		normal[i].Set(1, 0, 0);
	}
	const SkinInputs source{position, normal, nullptr, nullptr, nullptr, nullptr};
	int result = 0;
	const auto visit = [&](bool expected, bool valid) {
		bool hit = false;
		Probe::Mesh mesh{&page, 24};
		const auto *pairs = cache->Acquire(source, 24, hit, nullptr, nullptr, &mesh);
		result |= check(pairs && hit == expected && !!mesh.page == hit, "only warm hits can extend a skin span");
		if (hit && mesh.page) result |= check(mesh.Write([&] { return valid; }) == valid, "preserve writer decision");
	};
	visit(false, true);
	visit(true, true);
	visit(true, true);
	position[23].X = -0.0f;
	visit(false, true);
	result |= check(!page.size && page.rows[Probe::Cold].vertices == 48 &&
		page.rows[Probe::Below1K].split == 7, "a source edit ends the previous run before cache insertion");
	visit(true, true);
	visit(true, false);
	result |= check(!page.size && page.rows[Probe::Replay].meshes == 1 &&
		page.rows[Probe::Below1K].spans == 2 && page.accounted == 144, "count replays separately and split spans");
	page.Append(700, 10);
	page.Append(700, 30);
	page.Append(400, 40);
	page.Block(Probe::Custom, 24);
	result |= check(page.rows[Probe::From1K].split == 10 && page.rows[Probe::From1K].writer == 80,
		"two-lane estimate uses nearest whole-mesh vertex split, independent of observed time");
	for (unsigned i = 0; i < Probe::Limit + 1; ++i) page.Append(256, 1);
	page.Drain();
	result |= check(page.rows[Probe::From32K].maxMeshes == Probe::Limit &&
		page.rows[Probe::Below1K].spans == 3, "descriptor cap ends a span without dropping the tail");
	SkinRunCache plans;
	unsigned short links[24] = {};
	const auto visitPlan = [&](bool warm) {
		bool hit = false;
		Probe::Mesh mesh{&page, 24};
		const auto *plan = plans.Acquire(links, 24, hit, &mesh);
		result |= check(plan && hit == warm && !!mesh.page == hit, "only exact link hits retain the span");
		if (hit && mesh.page) mesh.Write([] { return true; });
	};
	visitPlan(false);
	visitPlan(true);
	links[23] = 63;
	visitPlan(false);
	result |= check(!page.size && page.rows[Probe::Cold].vertices == 96,
		"a changed binding ends a warm source span before plan insertion");
	return result;
}

#if defined(RTS_HAS_POSE_WIDE)
int skinPlaneCacheParity(bool avx2)
{
	using namespace rts::render;
	std::unique_ptr<SkinPlaneCache> cache(new (std::nothrow) SkinPlaneCache(avx2));
	if (!cache) return check(false, "skin plane fixture storage");
	Vector3 position[1027], normal[1027];
	for (int i = 0; i < 1027; ++i) {
		position[i].Set(i * 0.25f, i * -0.125f, -0.0f);
		normal[i].Set(-0.0f, 0.0f, i * -0.5f);
	}
	const SkinInputs src{position, normal, nullptr, nullptr, nullptr, nullptr};
	bool hit = false;
	unsigned long long source = ~0ull;
	const auto matches = [&](bool expectedHit, bool expectedBound = true) {
		const auto previous = source;
		bool bounded = !expectedBound;
		const auto planes = cache->Acquire(src, 24, hit, &source, &bounded);
		if (!planes.X || !planes.Y || !planes.Z || bounded != expectedBound ||
			hit != expectedHit || (previous == source) != hit) return false;
		for (int i = 0; i < 24; ++i) {
			const float x[] = {position[i].X, normal[i].X};
			const float y[] = {position[i].Y, normal[i].Y};
			const float z[] = {position[i].Z, normal[i].Z};
			if (memcmp(planes.X[i], x, sizeof(x)) || memcmp(planes.Y[i], y, sizeof(y)) ||
				memcmp(planes.Z[i], z, sizeof(z))) return false;
		}
		return true;
	};
	int result = check(matches(false) && matches(true), "plane cache cold fill and exact hit");
	normal[23].X = 0.0f;
	result |= check(matches(false) && matches(true), "last signed-zero edit rebuilds the planes");
	position[0].Z = std::bit_cast<float>(0x7fc12345u);
	result |= check(matches(false, false) && matches(true, false), "exceptional source bits invalidate and remain exact");
	const SkinInputs other{position + 4, normal + 4, nullptr, nullptr, nullptr, nullptr};
	for (int i = 0; i < 10; ++i) {
		position[1026].X += 1.0f;
		bool bounded = false;
		const auto planes = cache->Acquire(other, 1023, hit, nullptr, &bounded);
		result |= check(planes.X && planes.Y && planes.Z && !hit && bounded,
			"independent live edits wrap planar storage");
	}
	result |= check(matches(false, false) && matches(true, false), "wrapped planes rebuild stale sources");

	// Eight 1,023-vertex writes leave exactly eight slots in the ring.
	// Then force an exact end and an insertion at the beginning after wrap.
	cache.reset(new (std::nothrow) SkinPlaneCache(avx2));
	if (!cache) return result | check(false, "skin plane wrap storage");
	position[0].Z = -0.0f;
	for (int i = 0; i < 8; ++i) {
		position[1026].X += 1.0f;
		bool bounded = false;
		const auto planes = cache->Acquire(other, 1023, hit, &source, &bounded);
		result |= check(planes.X && !hit && bounded && source == static_cast<unsigned long long>(i) * 1023,
			"plane insert advances without crossing the ring end");
	}
	bool bounded = false;
	auto planes = cache->Acquire(src, 8, hit, &source, &bounded);
	result |= check(planes.X && !hit && bounded && source == 8184 &&
		!memcmp(planes.Z[7], &position[7].Z, sizeof(float)), "plane range ends at the last ring slot");
	planes = cache->Acquire(src, 9, hit, &source, &bounded);
	result |= check(planes.X && !hit && bounded && source == 8192 &&
		!memcmp(planes.X[8], &position[8].X, sizeof(float)), "next plane range starts after wrap");
	const SkinInputs missing{nullptr, normal, nullptr, nullptr, nullptr, nullptr};
	planes = cache->Acquire(missing, 24, hit);
	result |= check(!planes.X && !planes.Y && !planes.Z && !hit, "missing source declines plane storage");
	planes = cache->Acquire(src, 0, hit);
	result |= check(!planes.X && !hit, "zero-length plane source declines");
	planes = cache->Acquire(src, 1024, hit);
	result |= check(!planes.X && !hit, "oversized plane source declines");
	return result;
}

// Exercise the public stream dispatch and its complete 44-byte output.
int skinCompactParity(const char *scenario)
{
	using namespace rts::render;
	if (!strcmp(scenario, "unset") && _putenv_s("RTS_SKIN_COMPACT", ""))
		return check(false, "clear the compact option");
	if (strcmp(scenario, "tool")) rts::performance::SelectZeroHourDefaults();
	const bool native = rts::performance::UseNativeDefaults();
	int result = check(native == (strcmp(scenario, "tool") && strcmp(scenario, "optout")),
		"compact stream uses the title selection");
	auto *stream = NativeSkinStream::Current();
	if (!stream) {
		result |= check(!NativeSkinStream::GroupsEnabled(), "no stream without either request");
		return result;
	}
	const bool supported = SkinStreamSupported(SkinStreamCPU{});
	const bool expectedCompact = native && supported && NativeSkinStream::GroupsEnabled() &&
		nativeSettingExpected("RTS_SKIN_COMPACT") &&
		!rts::performance::IsOne(std::getenv("RTS_SKIN_PALETTE")) &&
		!rts::performance::IsOne(std::getenv("RTS_SKIN_RUNS")) &&
		!rts::performance::IsOne(std::getenv("RTS_SKIN_BANDS"));
	result |= check(stream->HasCompact() == expectedCompact,
		"compact follows the grouped native default unless overridden or displaced by another writer");
	result |= check(stream->HasColumns() == (expectedCompact &&
		rts::performance::IsOne(std::getenv("RTS_SKIN_COLUMNS"))),
		"columns require both explicit opt-in and the compact native writer");
	result |= check(stream->HasWarmPlan() == (expectedCompact && !stream->HasColumns() &&
		rts::performance::IsOne(std::getenv("RTS_SKIN_WARM"))),
		"warm plans require explicit opt-in and never displace the column writer");
	if (!supported) {
		result |= check(!stream->HasGroups() && !stream->HasCompact(), "unsupported CPU declines compact");
		return result ? result : 77;
	}
	struct Tree {
		Matrix3D bones[64];
		PivotClass pivots[64];
		mutable unsigned borrows = 0;
		int Num_Pivots() const { return 64; }
		const Matrix3D &Get_Transform(int bone) const { return bones[bone]; }
		const PivotClass *Skin_Pivots() const { ++borrows; return pivots; }
	} tree;
	for (int i = 0; i < 64; ++i) {
		tree.bones[i][0].Set(1.00000011920929f, -0.37f, 0.0f, -0.0f);
		tree.bones[i][1].Set(-0.317f, 0.95f, -0.17f, 163.125f + i);
		tree.bones[i][2].Set(0.03f, -0.91f, i - 1.3f, -17.3333f);
	}
	constexpr int capacity = 1032;
	Vector3 positions[capacity], normals[capacity];
	Vector2 uv[capacity];
	unsigned short links[capacity];
	VertexFormatXYZNDUV2 expected[capacity], actual[capacity];
	for (int i = 0; i < capacity; ++i) {
		positions[i].Set((i - 373) * 0.0773f, (i % 101) * -1.005f, (i % 43) * 0.091f);
		normals[i].Set(-0.0f, i % 7 ? 0.5f : -0.0f, (i % 13) * -0.0413f);
		uv[i] = Vector2(i * 0.071f, -0.0f);
		links[i] = 0;
	}
	positions[7].Set(0.99999988079071f, 1.0f, 0.0f);
	normals[8].X = std::bit_cast<float>(0x00000001u);
	uv[6].X = std::bit_cast<float>(0x7fc12345u);
	const unsigned saved = _mm_getcsr();
	const unsigned clean = (saved | _MM_MASK_MASK) & ~(_MM_EXCEPT_MASK | _MM_ROUND_MASK | 0x8040u);
	const auto compare = [&](int count, int start, unsigned mode, bool requireFast = false) {
		memset(expected, 0x5a, sizeof(expected));
		memset(actual, 0x5a, sizeof(actual));
		const SkinInputs input{positions + start, normals + start + 1,
			links + start, uv + start, nullptr, nullptr};
		for (int i = 0; i < 64; ++i) tree.pivots[i].Transform = tree.bones[i];
		tree.borrows = 0;
		_mm_setcsr(mode);
		PackSerialSkin<true>(tree, input, count, expected + start);
		const unsigned flags = _mm_getcsr();
		_mm_setcsr(mode);
		unsigned wide = ~0u, columns = ~0u, warm = ~0u;
		const bool accepted = stream->TryPack(tree, input, count, actual + start, &wide, &columns, &warm);
		const unsigned got = _mm_getcsr();
		_mm_setcsr(clean);
		const bool equal = accepted && got == flags && !memcmp(actual, expected, sizeof(actual));
		if (!equal) fprintf(stderr, "compact skin mismatch count=%d offset=%d MXCSR=%u\n", count, start, mode);
		result |= check(equal, "stream preserves all 44 vertex bytes, sentinels and FP flags");
		result |= check(wide <= static_cast<unsigned>(count) && (stream->HasCompact() || !wide),
			"only compact dispatch reports wide vertices");
		result |= check(!columns || (stream->HasColumns() && !wide && columns == static_cast<unsigned>(count)),
			"the column writer either completes the mesh or leaves it to the compact writer");
		result |= check(!warm || (stream->HasWarmPlan() && !columns && warm == static_cast<unsigned>(count)),
			"the warm plan either completes the mesh or leaves it to the compact writer");
		if (requireFast) result |= check(stream->HasColumns() ? columns > 0 :
			wide > 0 && (!stream->HasWarmPlan() || warm > 0),
			"compact dispatch writes a same-bone run through the selected fast path");
		if (stream->HasCompact()) result |= check(tree.borrows == 1, "compact dispatch borrows live pivots");
		return columns + warm;
	};
	for (int i = 0; i < capacity; ++i) links[i] = static_cast<unsigned short>((i / 3) % 4);
	compare(25, 1, clean);
	if (stream->HasCompact()) {
		result |= skinPlaneCacheParity(false);
		result |= skinPlaneCacheParity(true);
		for (int i = 0; i < capacity; ++i) links[i] = 2;
		compare(65, 1, clean, true);
		if (stream->HasColumns() || stream->HasWarmPlan()) {
			// Keep the same source while changing the plan and live bounds.
			for (int i = 0; i < capacity; ++i) links[i] = static_cast<unsigned short>(i & 1);
			result |= check(!compare(65, 1, clean), "fragmented links retain the compact writer");
			for (int i = 0; i < capacity; ++i) links[i] = i < 49 ? 0 : 63;
			const float original = tree.bones[63][2].W;
			tree.bones[63][2].W = std::bit_cast<float>(SkinAxisPairs::MagnitudeLimit);
			result |= check(!compare(65, 1, clean), "late unbounded row declines the plan");
			tree.bones[63][2].W = original;
			const float oldZ = positions[65].Z;
			positions[65].Z = std::bit_cast<float>(SkinAxisPairs::MagnitudeLimit);
			result |= check(!compare(65, 1, clean), "unbounded source declines the plan");
			positions[65].Z = oldZ;
			tree.bones[62][1].W = std::bit_cast<float>(0x7f800021u);
			result |= check(compare(65, 1, clean) == 65, "unreferenced signaling NaN never enters the plan");
			tree.bones[62][1].W = 163.125f + 62;
			// Wrap the source ring with a changed last vertex, then hit the new entry.
			const float end = normals[1024].Y;
			for (int i = 0; i < 10; ++i) {
				normals[1024].Y = i & 1 ? -0.0f : 0.0f;
				result |= check(compare(1023, 1, clean | _MM_ROUND_DOWN) == 1023 &&
					compare(1023, 1, clean) == 1023, "wrapped plans follow exact source identities");
			}
			normals[1024].Y = end;
		}
		if (stream->HasWarmPlan()) {
			// Include short scalar runs and every possible suffix of a
			// four-wide run in the same admitted plan, including bone 63.
			int end = 1;
			for (int length : {1, 7, 2, 6, 3, 5, 8, 9, 10, 11}) {
				const int next = end + length;
				while (end < next) links[end++] = static_cast<unsigned short>(length == 11 ? 63 : length);
			}
			for (unsigned rounding : {_MM_ROUND_NEAREST, _MM_ROUND_DOWN, _MM_ROUND_UP, _MM_ROUND_TOWARD_ZERO})
				result |= check(compare(end - 1, 1, clean | rounding | _MM_EXCEPT_DIV_ZERO) ==
					static_cast<unsigned>(end - 1), "warm plan handles mixed scalar runs and partial groups");
		}
		// All-same, alternating, short, mixed and long runs, including
		// partial SIMD groups at both ends of the live range.
		for (int span : {1, 2, 3, 4, 5, 7, 8, 9, 16, 31, 64, 1023}) {
			for (int i = 0; i < capacity; ++i)
				links[i] = static_cast<unsigned short>((i / span) % 3 == 0 ? 0 : (i / span) % 3 == 1 ? 1 : 63);
			for (int count : {24, 25, 26, 27, 31, 32, 33, 63, 64, 65, 127, 255, 1023})
				for (int start : {1, 2, 3, 4})
					compare(count, start, clean | _MM_ROUND_DOWN | _MM_EXCEPT_UNDERFLOW);
		}
		for (unsigned rounding : {_MM_ROUND_NEAREST, _MM_ROUND_DOWN, _MM_ROUND_UP, _MM_ROUND_TOWARD_ZERO})
			for (unsigned denorm : {0u, 0x40u, 0x8000u, 0x8040u})
				compare(65, 1, clean | rounding | denorm | _MM_EXCEPT_DIV_ZERO);

		// Reuse the same addresses after changing every independent input.
		for (int i = 0; i < capacity; ++i) links[i] = static_cast<unsigned short>((i / 5) & 1);
		compare(65, 1, clean);
		positions[24].X = -31.75f; compare(65, 1, clean);
		normals[25].Z = 0.125f; compare(65, 1, clean);
		uv[24].Y = -4.5f; compare(65, 1, clean);
		links[24] = 63; compare(65, 1, clean);
		tree.bones[63][1].W = -35.5f; compare(65, 1, clean);

		// Exceptional inputs may force a replay before the private page
		// is published, but must retain exact bytes and sticky FP flags.
		positions[24].X = std::bit_cast<float>(0x7f800021u); compare(65, 1, clean | _MM_EXCEPT_OVERFLOW);
		positions[24].X = 2.0f;
		normals[25].Z = std::bit_cast<float>(0x7f800000u); compare(65, 1, clean | _MM_ROUND_UP);
		normals[25].Z = -1.5f;
		tree.bones[63][0].X = std::bit_cast<float>(0xffc12345u); compare(65, 1, clean | _MM_EXCEPT_DIV_ZERO);
		tree.bones[63][0].X = 1.0f;

		// Put the end of every input and the output immediately before
		// separate inaccessible pages. Repeat once with a warm source.
		SYSTEM_INFO info{};
		GetSystemInfo(&info);
		const size_t page = info.dwPageSize;
		constexpr int guardedCount = 65;
		auto *memory = static_cast<unsigned char *>(VirtualAlloc(nullptr, 10 * page, MEM_RESERVE, PAGE_NOACCESS));
		bool committed = memory && page > guardedCount * sizeof(VertexFormatXYZNDUV2);
		for (int i = 0; committed && i < 5; ++i)
			committed = VirtualAlloc(memory + 2 * i * page, page, MEM_COMMIT, PAGE_READWRITE) != nullptr;
		if (committed) {
			auto *p = reinterpret_cast<Vector3 *>(memory + page - guardedCount * sizeof(Vector3));
			auto *n = reinterpret_cast<Vector3 *>(memory + 3 * page - guardedCount * sizeof(Vector3));
			auto *t = reinterpret_cast<Vector2 *>(memory + 5 * page - guardedCount * sizeof(Vector2));
			auto *binding = reinterpret_cast<unsigned short *>(memory + 7 * page - guardedCount * sizeof(unsigned short));
			auto *guarded = reinterpret_cast<VertexFormatXYZNDUV2 *>(memory + 9 * page - guardedCount * sizeof(VertexFormatXYZNDUV2));
			memcpy(p, positions + 1, guardedCount * sizeof(Vector3));
			memcpy(n, normals + 2, guardedCount * sizeof(Vector3));
			memcpy(t, uv + 1, guardedCount * sizeof(Vector2));
			for (int i = 0; i < guardedCount; ++i) binding[i] = 2;
			const SkinInputs input{p, n, binding, t, nullptr, nullptr};
			for (int i = 0; i < 64; ++i) tree.pivots[i].Transform = tree.bones[i];
			_mm_setcsr(clean);
			PackSerialSkin<true>(tree, input, guardedCount, expected);
			const unsigned flags = _mm_getcsr();
			for (int repeat = 0; repeat < 2; ++repeat) {
				memset(memory + 8 * page, 0x5a, page);
				_mm_setcsr(clean);
				unsigned wide = ~0u, columns = ~0u, warm = ~0u;
				const bool accepted = stream->TryPack(tree, input, guardedCount, guarded, &wide, &columns, &warm);
				const unsigned got = _mm_getcsr();
				_mm_setcsr(clean);
				result |= check(accepted && flags == got &&
					(stream->HasColumns() ? (columns == guardedCount && !wide) : (wide == 64 && !columns)) &&
					warm == (stream->HasWarmPlan() ? guardedCount : 0u) &&
					!memcmp(guarded, expected, guardedCount * sizeof(*guarded)) &&
					memory[9 * page - guardedCount * sizeof(*guarded) - 1] == 0x5a,
					"guarded compact inputs and output stop at each page boundary");
			}
		} else result |= check(false, "reserve guarded compact inputs and output");
		if (memory) VirtualFree(memory, 0, MEM_RELEASE);
	}
	// Rejected formats, links and sizes leave the destination untouched and
	// must not report a partially written compact run.
	memset(actual, 0x5a, sizeof(actual));
	memset(expected, 0x5a, sizeof(expected));
	SkinInputs rejected{positions, normals, links, uv, nullptr, nullptr};
	const auto decline = [&](int count) {
		unsigned wide = ~0u, columns = ~0u, warm = ~0u;
		const bool accepted = stream->TryPack(tree, rejected, count, actual, &wide, &columns, &warm);
		result |= check(!accepted && !wide && !columns && !warm && !memcmp(actual, expected, sizeof(actual)),
			"declined stream leaves all bytes untouched and clears the wide count");
	};
	decline(23); decline(1024);
	rejected.UV1 = uv; decline(24); rejected.UV1 = nullptr;
	unsigned color[capacity] = {};
	rejected.Diffuse = color; decline(24); rejected.Diffuse = nullptr;
	const auto oldLink = links[23]; links[23] = 65535; decline(24); links[23] = oldLink;
	_mm_setcsr(clean & ~_MM_MASK_INVALID);
	decline(24);
	_mm_setcsr(saved);
	return result;
}
#endif

int skinStreamParity()
{
	using namespace rts::render;
	struct CPU {
		int maxLeaf = 7, features = 7 << 26, extended = 1 << 5;
		unsigned state = 6;
		mutable int reads = 0;
		void Query(int leaf, int *words) const {
			words[0] = maxLeaf;
			words[1] = leaf == 7 ? extended : 0;
			words[2] = leaf == 1 ? features : 0;
		}
		unsigned XState() const { ++reads; return state; }
	};
	int result = skinLinkParity();
	result |= skinWindowParity();
	result |= skinSpanAccounting();
	result |= check(SkinStreamSupported(CPU{}), "complete AVX2 and OS support");
	for (int bit : {0, 26, 27, 28}) {
		CPU cpu;
		if (!bit) cpu.maxLeaf = 6;
		else cpu.features &= ~(1 << bit);
		result |= check(!SkinStreamSupported(cpu) && !cpu.reads, "never query unavailable XSTATE");
	}
	for (unsigned state : {0u, 2u, 4u, 6u}) {
		CPU cpu;
		cpu.state = state;
		if (state == 6) cpu.extended = 0;
		result |= check(!SkinStreamSupported(cpu), "require both OS register sets and AVX2");
	}
	auto *stream = NativeSkinStream::Current();
	result |= check(bool(stream) == (nativeSettingExpected("RTS_SKIN_STREAM") || NativeSkinStream::GroupsEnabled()),
		"skin stream respects the title default and explicit groups");
	if (!stream || result) return result;
	struct Palette {
		Matrix3D bones[64];
		int count = 64;
		int Num_Pivots() const { return count; }
		const Matrix3D &Get_Transform(int index) const { return bones[index]; }
#if defined(RTS_HAS_POSE_WIDE)
		PivotClass pivots[64];
		mutable unsigned borrows = 0;
		const PivotClass *Skin_Pivots() const { ++borrows; return pivots; }
#endif
	} tree;
	for (int i = 0; i < 64; ++i) {
		tree.bones[i][0].Set(1.00000011920929f, -1.0f, 0.0f, -0.0f);
		tree.bones[i][1].Set(-0.317f, 0.95f, -0.17f, 163.125f + i);
		tree.bones[i][2].Set(0.03f, -0.91f, i - 1.3f, -17.3333f);
	}
	constexpr int capacity = 1032;
	Vector3 positions[capacity], normals[capacity];
	unsigned short links[capacity];
	Vector2 uv[capacity];
	VertexFormatXYZNDUV2 expected[capacity], actual[capacity];
	for (int i = 0; i < capacity; ++i) {
		positions[i].Set((i - 373) * 0.0773f, (i % 101) * -1.005f, (i % 43) * 0.091f);
		normals[i].Set(-0.0f, i % 7 ? 0.5f : -0.0f, (i % 13) * -0.0413f);
		uv[i] = Vector2(i * 0.071f, -0.0f);
		links[i] = static_cast<unsigned short>(i < 20 ? i % 3 : (i / 19) % 64);
	}
	positions[7].Set(0.99999988079071f, 1.0f, 0.0f); // Rounding between product and sum matters.
	normals[8].Set(std::bit_cast<float>(0x00000001u), -0.0f, 0.0f);
	uv[6].X = std::bit_cast<float>(0x7fc12345u);
	SkinInputs src{positions, normals, links, uv, nullptr, nullptr};
	if (!SkinStreamSupported(SkinStreamCPU{})) {
#if defined(RTS_HAS_POSE_WIDE)
		if (stream->HasBands()) return 1;
#endif
		if (stream->HasGroups() || stream->HasPalette() || stream->HasRuns() ||
			stream->HasWindow() || stream->TryPack(tree, src, 128, actual)) return 1;
		return 77;
	}
	result |= check(stream->HasGroups() == NativeSkinStream::GroupsEnabled(), "supported group dispatch allocation");
	const char *palette = std::getenv("RTS_SKIN_PALETTE");
	result |= check(stream->HasPalette() == (stream->HasGroups() && palette && !strcmp(palette, "1")),
		"only an explicit request with grouped skinning may use a palette");
	const char *runs = std::getenv("RTS_SKIN_RUNS");
	result |= check(stream->HasRuns() == (stream->HasGroups() && !stream->HasPalette() && runs && !strcmp(runs, "1")),
		"runs require an explicit request and groups, with palette taking precedence");
#if defined(RTS_HAS_POSE_WIDE)
	const char *bands = std::getenv("RTS_SKIN_BANDS");
	result |= check(stream->HasBands() == (rts::performance::UseNativeDefaults() && stream->HasGroups() &&
		!stream->HasPalette() && !stream->HasRuns() && bands && !strcmp(bands, "1")),
		"only an explicit direct grouped request selects the bounded run writer");
#endif
#if defined(_CPPRTTI) || defined(__cpp_rtti)
	const char *window = std::getenv("RTS_SKIN_WINDOW");
	result |= check(stream->HasWindow() == (stream->HasGroups() && window && !strcmp(window, "1")),
		"skin window requires an explicit request and native grouped skinning");
#else
	result |= check(!stream->HasWindow(), "skin window never dispatches without RTTI");
#endif
	const unsigned saved = _mm_getcsr();
	const unsigned clean = (saved | _MM_MASK_MASK) & ~(_MM_EXCEPT_MASK | _MM_ROUND_MASK | 0x8040u);
	const bool direct = stream->HasGroups() && !stream->HasPalette() && !stream->HasRuns();
	{
		// Keep the subnormal in normals[8] outside the accepted span. UV
		// contains a NaN payload and signed zeros, copied without arithmetic.
		auto probe = std::make_unique<SkinSnapshotProbe>();
		using Probe = SkinSnapshotProbe;
		const SkinInputs sample{positions + 10, normals + 10, links + 10, uv, nullptr, nullptr};
		const unsigned mode = clean | _MM_EXCEPT_INEXACT;
		const auto prepare = [&] { return probe->Prepare(tree, sample, 32, mode); };
		result |= check(probe->Prepare(tree, sample, 32, clean) == Probe::Mode &&
			probe->Prepare(tree, sample, 32, mode & ~_MM_MASK_INVALID) == Probe::Mode &&
			probe->Prepare(tree, src, 32, mode) == Probe::Model, "reject observable FP changes");
		_mm_setcsr(mode);
		PackSerialSkin<true>(tree, sample, 32, expected);
		const bool captured = prepare() == Probe::Ready;
		result |= check(captured && !probe->hit && probe->bones == 3, "capture referenced bones");
		const auto old = tree.bones[1];
		const auto value = positions[10];
		tree.bones[1][0].W = 1.0f;
		positions[10].X = 0;
		uv[6].X = 1;
		links[10] = 63;
		result |= check(captured && probe->Replay() && !memcmp(probe->output, expected, 32 * sizeof(*expected)) &&
			_mm_getcsr() == mode, "replay owns all inputs and preserves FP flags");
		positions[10] = value;
		links[10] = 1;
		result |= check(prepare() == Probe::Ready && !probe->hit && prepare() == Probe::Ready && probe->hit,
			"UV edit invalidates static data");
		links[10] = 63;
		result |= check(prepare() == Probe::Ready && !probe->hit && probe->bones == 4, "high bone link invalidates data");
		tree.count = 63;
		result |= check(prepare() == Probe::Model, "cached links need the current pivot bound");
		tree.count = 64;
		tree.bones[1][0].W = std::bit_cast<float>(1u);
		result |= check(prepare() == Probe::Pose, "pose is checked even when static inputs match");
		tree.bones[1] = old;
		probe->Reset();
		result |= check(prepare() == Probe::Ready && !probe->hit, "each sampled page starts cold");
		links[10] = 1;
		uv[6].X = std::bit_cast<float>(0x7fc12345u);

		probe->Reset();
		SkinEligibilitySample page{};
		const auto observe = [&](unsigned controls, bool plain = true) {
			const auto status = probe->Prepare(tree, sample, 32, controls, true);
			page.Record(*probe, status, 32, 7, 19, plain);
			return status;
		};
		for (unsigned rounding : {_MM_ROUND_DOWN, _MM_ROUND_UP, _MM_ROUND_TOWARD_ZERO})
			result |= check(observe(mode | rounding) == Probe::Rounding, "GPU probe requires nearest rounding");
		result |= check(page.rounded == 96 && !page.insertions && !page.readyMeshes &&
			observe(clean) == Probe::Mode, "rejected controls never prime the GPU source cache");
		for (unsigned i = 0; i < 8; ++i) {
			uv[6].X = std::bit_cast<float>(0x7fc12345u + i);
			result |= check(observe(mode) == Probe::Ready && probe->inserted && !probe->hit &&
				!probe->evicted, "different UV payloads fit in eight distinct content slots");
		}
		uv[6].X = std::bit_cast<float>(0x7fc12345u);
		result |= check(observe(mode) == Probe::Ready && probe->hit && !probe->inserted &&
			page.insertions == 8 && page.insertedVertices == 256 && page.readyMeshes == 9 &&
			page.attempts == 13 && page.hitMeshes == 1 && page.hitWriter == 19 &&
			page.hitCapture == 7 && page.missCapture == 56, "nonadjacent source hit and timing partitions");
		result |= check(!page.WholePage(13 * 32, true, true, 0),
			"one declined span excludes the whole page");
		page = {};
		uv[6].X = 1;
		result |= check(observe(mode) == Probe::Ready && page.evictions == 1 &&
			page.WholePage(32, true, true, 0), "ninth source reports eviction separately from eligibility");
		result |= check(!page.WholePage(32, false, true, 0) && !page.WholePage(32, true, false, 0) &&
			!page.WholePage(32, true, true, 1), "require direct commit and replay parity");
		for (auto *blocked : {&page.sorted, &page.deferred, &page.split, &page.procedural,
				&page.extraPass, &page.specialState}) {
			*blocked = true;
			result |= check(!page.WholePage(32, true, true, 0), "category or page obstacle blocks admission");
			*blocked = false;
		}
		tree.bones[1][0].W = std::bit_cast<float>(1u);
		result |= check(observe(mode) == Probe::Pose && probe->hit && !page.hitMeshes,
			"a matched source cannot hide a changed pose or count as a ready hit");
		tree.bones[1] = old;
		result |= check(observe(mode, false) == Probe::Ready && !page.WholePage(64, true, true, 0) &&
			page.plainVertices == 32 && page.readyMeshes == 2, "keep capture and leaf eligibility separate");
		uv[6].X = std::bit_cast<float>(0x7fc12345u);
		_mm_setcsr(saved);
	}
	const auto compare = [&](int count, int start, unsigned mode, const unsigned short *guarded = nullptr) {
		memset(actual, 0x5a, sizeof(actual));
		memset(expected, 0x5a, sizeof(expected));
		const auto *liveLinks = guarded ? guarded : links + start;
		const SkinInputs in{positions+start, normals+start+1, liveLinks, uv+start, nullptr, nullptr};
#if defined(RTS_HAS_POSE_WIDE)
		// Keep the oracle independent of the real pivot stride. Include
		// same-address control edits and NaN payloads on every comparison.
		for (int i = 0; i < tree.count; ++i) tree.pivots[i].Transform = tree.bones[i];
		tree.borrows = 0;
#endif
		_mm_setcsr(mode);
		PackSerialSkin<true>(tree, in, count, expected + start);
		const unsigned flags = _mm_getcsr();
		_mm_setcsr(mode);
		const bool accepted = stream->TryPack(tree, in, count, actual + start);
		const bool equal = accepted && flags == _mm_getcsr() && !memcmp(actual, expected, sizeof(actual));
		_mm_setcsr(clean);
#if defined(RTS_HAS_POSE_WIDE)
		result |= check(tree.borrows == unsigned(direct), "only the live grouped writer borrows pivots");
#endif
		if (!equal) fprintf(stderr, "skin stream mismatch count=%d offset=%d MXCSR=%u\n", count, start, mode);
		return check(equal, "live packed bytes, guards and FP status match SSE");
	};
	for (unsigned rounding : {_MM_ROUND_NEAREST, _MM_ROUND_DOWN, _MM_ROUND_UP, _MM_ROUND_TOWARD_ZERO})
		for (unsigned denorm : {0u, 0x40u, 0x8000u, 0x8040u})
			for (int start = 1; start <= 4; ++start)
				for (int count : {24, 25, 31, 32, 33, 65, 255, 1023}) {
					result |= compare(count, start, clean | rounding | denorm | _MM_EXCEPT_UNDERFLOW);
					if (stream->HasGroups())
						result |= compare(count, start, clean | rounding | denorm | _MM_EXCEPT_UNDERFLOW);
				}
	if (stream->HasGroups()) {
		// The last link borders an inaccessible page. The palette and
		// run writers also get null pointers for every unused matrix.
		SYSTEM_INFO info{};
		GetSystemInfo(&info);
		const size_t page = info.dwPageSize;
		auto *memory = static_cast<unsigned char *>(VirtualAlloc(nullptr, 2 * page, MEM_RESERVE, PAGE_NOACCESS));
		if (memory && page >= capacity * sizeof(unsigned short) &&
			VirtualAlloc(memory, page, MEM_COMMIT, PAGE_READWRITE)) {
			SkinAxisPairs pairs[capacity];
			for (int i = 0; i < capacity; ++i)
				pairs[i] = {{positions[i].X, normals[i].X}, {positions[i].Y, normals[i].Y},
					{positions[i].Z, normals[i].Z}};
			SkinRunCache layouts;
			for (int n : {24, 25, 26, 27, 63, 64, 65, 1023}) {
				auto *indices = reinterpret_cast<unsigned short *>(memory + page - n * sizeof(unsigned short));
				if (direct) {
					// A final uninterrupted run exercises every tail length.
					for (int i = 0; i < n; ++i) indices[i] = 63;
					result |= compare(n, 1, clean, indices);
					// End with two exact groups on different bones after
					// each possible scalar tail. The guard follows link n-1.
					for (int i = 0; i < n - 8; ++i) indices[i] = 0;
					for (int i = n - 8; i < n - 4; ++i) indices[i] = 1;
					result |= compare(n, 1, clean | _MM_ROUND_UP | _MM_EXCEPT_DIV_ZERO, indices);
					// Crossing an exact group must also recheck the next matrix.
					const float original = tree.bones[63][0].W;
					tree.bones[63][0].W = std::bit_cast<float>(0x7f800021u);
					result |= compare(n, 1, clean | _MM_EXCEPT_OVERFLOW, indices);
					tree.bones[63][0].W = original;
					// Reuse the storage with a mismatch in the last lane.
					indices[n - 1] = 0;
					result |= compare(n, 1, clean | _MM_ROUND_DOWN | _MM_EXCEPT_UNDERFLOW, indices);
					continue;
				}
				const Matrix3D *view[64] = {};
				for (int i = 0; i < n; ++i) {
					const int k = n == 24 ? 63 : stream->HasRuns() ? ((i / 17) & 1 ? 0 : 63) :
						n < 32 ? (i % 2 ? 0 : 63) : ((i * 29 + 7) & 63);
					indices[i] = static_cast<unsigned short>(k);
					view[k] = &tree.bones[k];
				}
				SkinInputs in = src;
				in.Links = indices;
				memset(actual, 0x5a, sizeof(actual));
				memset(expected, 0x5a, sizeof(expected));
				_mm_setcsr(clean);
				PackSerialSkin<true>(tree, in, n, expected + 1);
				const unsigned flags = _mm_getcsr();
				_mm_setcsr(clean);
				bool accepted;
				if (stream->HasRuns()) {
					bool hit;
					const auto *plan = layouts.Acquire(indices, n, hit);
					accepted = plan && !hit && layouts.Acquire(indices, n, hit) == plan && hit &&
						PackSkinRunsAVX2(view, in, actual + 1, pairs, *plan);
				} else accepted = PackSkinPaletteAVX2(view, in, n, actual + 1, pairs);
				result |= check(accepted && _mm_getcsr() == flags && !memcmp(expected, actual, sizeof(actual)),
					"bounded matrix loads and guarded links preserve vertex bytes and flags");
			}
		} else result |= check(false, "reserve guarded skin links");
		if (memory) VirtualFree(memory, 0, MEM_RELEASE);
		if (direct) {
			// Put a change at every position in a four-link probe, both
			// on entry and after one or more successful probes.
			for (int span = 1; span <= 13; ++span) {
				for (int i = 0; i < 65; ++i) links[i] = ((i / span) & 1) ? 63 : 0;
				result |= compare(65, 0, clean | _MM_ROUND_DOWN | _MM_EXCEPT_DIV_ZERO);
			}
			// Repeat the 13-vertex spans with an exceptional matrix between
			// bounded runs. A replay must replace the entire private range.
			const float original = tree.bones[63][0].W;
			tree.bones[63][0].W = std::bit_cast<float>(0x7f800021u);
			result |= compare(65, 0, clean | _MM_EXCEPT_OVERFLOW);
			tree.bones[63][0].W = original;
		}
	}
#if defined(RTS_HAS_POSE_WIDE)
	if (stream->HasBands()) {
		// Spans of one through eleven cover every four/two/one tail.
		// The last link edit brings a previously unused signaling NaN into the plan.
		constexpr int n = 66;
		SkinAxisPairs pairs[n];
		int index = 0;
		for (int span = 1; span <= 11; ++span)
			for (int j = 0; j < span; ++j)
				links[index++] = static_cast<unsigned short>(span == 11 ? 63 : span);
		for (int i = 0; i < n; ++i) {
			const auto &p = positions[i];
			const auto &v = normals[i + 1];
			pairs[i] = {{p.X, v.X}, {p.Y, v.Y}, {p.Z, v.Z}};
		}
		const SkinInputs in{positions, normals + 1, links, uv, nullptr, nullptr};
		SkinRunCache layouts;
		const auto original = tree.bones[0];
		tree.bones[0][2].W = std::bit_cast<float>(0x7f800021u);
		const auto probe = [&](bool accepted, bool warm, unsigned mode) {
			// First check the complete dispatch, including the normal
			// writer or NaN replay on any rejected matrix.
			result |= compare(n, 0, mode);
			bool hit = false;
			const auto *plan = layouts.Acquire(links, n, hit);
			result |= check(plan && hit == warm, "live run cache compares every link");
			if (!plan) return;
			memset(actual, 0x5a, sizeof(actual));
			memset(expected, 0x5a, sizeof(expected));
			_mm_setcsr(mode);
			if (accepted) PackSerialSkin<true>(tree, in, n, expected + 1);
			const unsigned flags = _mm_getcsr();
			_mm_setcsr(mode);
			const bool wrote = PackSkinBandsAVX2(tree.pivots, in, actual + 1, pairs, *plan);
			const unsigned status = _mm_getcsr();
			_mm_setcsr(clean);
			result |= check(wrote == accepted && flags == status && !memcmp(actual, expected, sizeof(actual)),
				"band writer matches SSE or declines before arithmetic and stores");
		};
		const unsigned mode = clean | _MM_ROUND_DOWN | _MM_EXCEPT_DIV_ZERO;
		probe(true, false, mode);
		probe(true, true, clean | _MM_ROUND_UP | 0x8040u);
		const float x = tree.bones[1][0].X, w = tree.bones[6][1].W, z = tree.bones[63][2].Z;
		tree.bones[1][0].X = std::bit_cast<float>(0x5d7fffffu);
		probe(true, true, mode);
		tree.bones[1][0].X = std::bit_cast<float>(0x5d800000u);
		probe(false, true, mode);
		tree.bones[1][0].X = x;
		tree.bones[6][1].W = std::bit_cast<float>(0xdd800000u);
		probe(false, true, mode);
		tree.bones[6][1].W = w;
		tree.bones[63][2].Z = std::bit_cast<float>(0x7f800021u);
		probe(false, true, mode);
		tree.bones[63][2].Z = z;
		links[n - 1] = 0;
		probe(false, false, mode);
		tree.bones[0] = original;
		probe(true, true, mode);
	}
#endif
	// Same addresses after changes to a control, a binding and vertex data.
	// The first and last run can use the same bone without being merged.
	for (int i = 0; i < 24; ++i) links[i] = i > 0 && i < 14 ? 2 : 1;
	result |= compare(24, 0, clean);
	tree.bones[1][1].W = -35.5f;
	uv[0].Y = -14.0f;
	result |= compare(24, 0, clean);
	tree.bones[63][1].W = 107.75f;
	links[23] = 63;
	uv[23].X = -1.25f;
	result |= compare(24, 0, clean);
	normals[24].Z = -1.5f;
	result |= compare(24, 0, clean);
	positions[23].Y = 101.011f;
	result |= compare(24, 0, clean);
#if defined(RTS_HAS_POSE_WIDE)
	if (direct) {
		// Reuse exactly the same source and matrix addresses. Check the
		// classification and raw leaf decision as well as the final SSE
		// bytes, guards and FP flags after any required replay.
		std::unique_ptr<SkinGroupCache> layouts(new (std::nothrow) SkinGroupCache(true));
		if (!layouts) { _mm_setcsr(saved); return 1; }
		const SkinInputs in{positions, normals + 1, links, uv, nullptr, nullptr};
		const auto probe = [&](bool hit, bool inRange, bool valid) {
			bool warm = false, bounded = false;
			const auto *pairs = layouts->Acquire(in, 24, warm, nullptr, &bounded);
			result |= check(pairs && warm == hit && bounded == inRange, "source bound follows exact layout bytes");
			result |= compare(24, 0, clean | _MM_EXCEPT_DIV_ZERO);
			result |= compare(24, 0, clean | _MM_ROUND_UP);
			result |= compare(24, 0, clean | _MM_FLUSH_ZERO_MASK | 0x40u);
			result |= check(pairs && PackSkinPivotsAVX2(tree.pivots, in, 24, actual, pairs, bounded) == valid,
				"unusual runs still detect NaNs before publication");
			_mm_setcsr(clean);
		};
		const auto original = tree.bones[2];
		positions[23].X = std::bit_cast<float>(0x5d7fffffu);
		probe(false, true, true);
		// A bad middle run must survive the subsequent clean runs.
		tree.bones[2][0].W = std::bit_cast<float>(0xffc12345u);
		probe(true, true, false);
		tree.bones[2][0].W = std::bit_cast<float>(0x7f800021u);
		probe(true, true, false);
		tree.bones[2] = original;
		probe(true, true, true);
		positions[23].X = std::bit_cast<float>(0xdd800000u);
		probe(false, false, true);
		positions[23].X = 2.0f;
		normals[24].Z = std::bit_cast<float>(0x7f800000u); // Z coefficient is zero in row X.
		probe(false, false, false);
		probe(true, false, false);
		normals[24].Z = -1.5f;
		// Finite but too large. Opposite products overflow before addition.
		const auto last = tree.bones[63];
		tree.bones[63][0].Set(std::bit_cast<float>(0x7f7fffffu), std::bit_cast<float>(0xff7fffffu), 0.0f, 0.0f);
		probe(false, true, false);
		tree.bones[63] = last;
		probe(true, true, true);
	}
#endif
	positions[23].X = std::bit_cast<float>(0x7fc12345u);
	tree.bones[63][0].X = std::bit_cast<float>(0xffc54321u);
	result |= compare(24, 0, clean);
#if defined(RTS_HAS_POSE_WIDE)
	tree.borrows = 0;
#endif
	tree.count = 63;
	result |= check(!stream->TryPack(tree, src, 24, actual), "out-of-range final binding declines");
	tree.count = 64;
	links[23] = 65535;
	result |= check(!stream->TryPack(tree, src, 24, actual), "invalid unsigned link declines before palette lookup");
	links[23] = 63;
	result |= check(!stream->TryPack(tree, src, 23, actual) && !stream->TryPack(tree, src, 1024, actual),
		"tiny and parallel-size skins retain the ordinary path");
	_mm_setcsr(clean & ~_MM_MASK_INVALID);
	const bool unmasked = stream->TryPack(tree, src, 24, actual);
	_mm_setcsr(clean);
	src.UV1 = uv;
	result |= check(!unmasked && !stream->TryPack(tree, src, 24, actual) &&
		!memcmp(expected, actual, sizeof(actual)), "declines never write any destination byte");
#if defined(RTS_HAS_POSE_WIDE)
	result |= check(!tree.borrows, "rejected links, counts, FP state and formats never borrow pivots");
#endif
	_mm_setcsr(saved);
	return result;
}

// Each CTest invocation gets a new process. The renderer samples settings
// only once, after WinMain has selected the title's native defaults.
int poseDefaultsParity(const char *scenario)
{
	using namespace rts::animation;
	using rts::render::NativeSkinStream;
	struct Startup {
		const char *name, *selection, *feature;
		bool title, general, titleOnly;
	};
	const Startup cases[] = {
		{"tool", nullptr, "", false, false, false},
		{"tool_explicit", nullptr, "1", false, true, false},
		{"defaults", "", "", true, true, true},
		{"selected", "1", "", true, true, true},
		{"optout", "0", "", false, false, false},
		{"invalid_title", "10", "", false, false, false},
		{"override", "0", "1", false, true, false},
		{"disabled", "1", "0", true, false, false},
		{"invalid", "1", "10", true, false, false},
	};
	for (const auto &test : cases) {
		if (strcmp(test.name, scenario)) continue;
		if (rts::performance::UseNativeDefaults()) return check(false, "tool startup must be unselected");
		for (const char *name : {"RTS_ANIM_STREAM", "RTS_POSE_KEYS", "RTS_POSE_ROWS", "RTS_MESH_VISIT", "RTS_CASTER_EPOCHS",
			"RTS_POSE_PAGE", "RTS_PIVOT_PAGE", "RTS_SKIN_AHEAD", "RTS_SKIN_GROUPS", "RTS_SKIN_PALETTE",
			"RTS_SKIN_RUNS", "RTS_SKIN_BANDS", "RTS_SKIN_WINDOW", "RTS_BONES_TRACE"})
			if (_putenv_s(name, "")) return check(false, "clear unrelated native settings");
		for (const char *name : {"RTS_POSE_VISIT", "RTS_POSE_EQUAL", "RTS_POSE_LANES", "RTS_POSE_PACK",
			"RTS_SKIN_STREAM", "RTS_SKIN_COMPACT", "RTS_BONES_HINT", "RTS_BONES_STABLE"})
			if (_putenv_s(name, test.feature)) return check(false, "set per-feature options");
		// Leave groups implicit for a disabled stream. An explicit 1
		// must still require the title even in tools requesting the stream.
		if (test.general && _putenv_s("RTS_SKIN_GROUPS", test.feature)) return 1;
		if (test.selection) {
			if (_putenv_s("RTS_ZH_OPTIMIZATIONS", test.selection)) return 1;
			rts::performance::SelectZeroHourDefaults();
		}
		int result = check(rts::performance::UseNativeDefaults() == test.title, "title selection");
#if !defined(_M_ARM64EC)
		namespace pilot = rts::animation::bone_pilot;
		const auto &bones = pilot::Current();
		result |= check(bones.hints == (test.titleOnly ? pilot::Hints::Active : pilot::Hints::Original) &&
			bones.stable == test.titleOnly && !bones.trace, "only native defaults filter hints and stable stores");
		result |= clipOffsetParity(test.title);
#endif
#if defined(_CPPRTTI) || defined(__cpp_rtti)
		struct Owner { virtual ~Owner() = default; } plain;
		struct Custom : Owner {} custom;
		result |= check(PoseVisitsEnabled(plain) == test.general && !PoseVisitsEnabled<Owner>(custom),
			"pose visits require the exact owner type");
#endif
		result |= check(bool(PoseLaneCounters::Current()) == test.general &&
			rts::performance::PoseEqualEnabled() == test.titleOnly &&
			bool(PoseIntervalStream::Current()) == test.titleOnly, "pose startup choices");
		auto *stream = NativeSkinStream::Current();
		const bool avx2 = rts::render::SkinStreamSupported(rts::render::SkinStreamCPU{});
		result |= check(bool(stream) == test.general && NativeSkinStream::GroupsEnabled() == test.titleOnly &&
			(!stream || stream->HasGroups() == (test.titleOnly && avx2)), "skin startup and CPU admission");
#if defined(RTS_HAS_POSE_WIDE)
		result |= check(!stream || (stream->HasCompact() == (test.titleOnly && avx2) && !stream->HasBands()),
			"compact follows native groups and CPU admission while bands stay opt-in");
#endif
		result |= check(!PosePageEnabled() && !PivotPageEnabled() && !rts::render::NativeSkinAhead::Current() &&
			(!stream || (!stream->HasPalette() && !stream->HasRuns() && !stream->HasWindow())),
			"speculative jobs, palette, runs and window remain disabled");
		if (test.titleOnly) {
			result |= hierarchyPublicationParity();
			result |= appliedPoseParity();
			result |= streamedKeyParity();
			result |= packedPoseKeyParity();
			if (avx2) result |= skinStreamParity();
		}
		return result;
	}
	return check(false, "unknown pose startup scenario");
}
#endif

int batchSkinParity()
{
	using Batch = rts::render::NativeSkinBatch;
	using rts::render::SkinInputs;
	using rts::render::TryPackSerialSkin;
	struct Palette {
		Matrix3D Bones[64];
		int Count = 64;
		int Num_Pivots() const { return Count; }
		const Matrix3D &Get_Transform(int i) const { return Bones[i]; }
	} tree;
	const int n = 257;
	const unsigned meshes = 136, capacity = (n + 1) * meshes;
	Vector3 positions[n], normals[n];
	unsigned short links[n];
	Vector2 uv[n], uv2[n];
	unsigned colors[n];
	for (int i = 0; i < 64; ++i) {
		tree.Bones[i][0].Set(-0.17f, 0.21f, 0.95f, -0.0f);
		tree.Bones[i][1].Set(0.19f, 0.72f, -0.05f, float(i));
		tree.Bones[i][2].Set(0.81f, 0.01f, 0.02f, -317.377f);
	}
	for (int i = 0; i < n; ++i) {
		positions[i].Set((i - 127) * 0.037f, -0.0f, i * 0.00013f);
		normals[i].Set(0.71f, i % 2 ? -0.0f : 1.0e-38f, -0.037f);
		links[i] = static_cast<unsigned short>(i % 9 == 0 ? 63 : i / 19);
		uv[i] = Vector2(0.071f, -0.0f);
		uv2[i] = Vector2(-0.5f, i * 0.071f);
		colors[i] = 0x80123456u + i;
	}
	const SkinInputs full = {positions, normals, links, uv, uv2, colors};
	std::vector<VertexFormatXYZNDUV2> actual(capacity + 2), expected(capacity + 2);
	const size_t bytes = actual.size() * sizeof(actual[0]);
	auto &jobs = rts::JobSystem::instance();
	const unsigned saved = _mm_getcsr();
	const unsigned clean = (saved | _MM_MASK_MASK) & ~(_MM_ROUND_MASK | _MM_EXCEPT_MASK);
	_mm_setcsr(clean);
	int result = 0;
	memset(actual.data(), 0xa5, bytes);
	memset(expected.data(), 0xa5, bytes);
	{
		Batch off(false, actual.data(), capacity);
		Batch small(true, actual.data(), 1024);
		result |= check(!off.Queue(tree, full, n, 0) && !small.Queue(tree, full, n, 0),
			"disabled and small pages bypass skin batching");
		Batch page(true, actual.data(), capacity);
		Batch nested(true, actual.data(), capacity);
		result |= check(!nested.Queue(tree, full, n, 0) && !page.Queue(tree, full, n, capacity - n + 1) &&
			!page.Queue(tree, full, 1024, 0), "nested, out-of-page and large skins bypass");
		links[n - 1] = 64;
		result |= check(!page.Queue(tree, full, n, 0), "invalid last link rejects the complete snapshot");
		links[n - 1] = 63;
		_mm_setcsr(clean & ~_MM_MASK_INVALID);
		const bool unmasked = page.Queue(tree, full, n, 0);
		_mm_setcsr(clean);
		result |= check(!unmasked && page.Queue(tree, full, n, 1) &&
			!page.Queue(tree, full, n, n) && TryPackSerialSkin(tree, full, n, expected.data() + 1),
			"masked FP and nonoverlapping page reservations required");
		tree.Count = 63;
		result |= check(!page.Queue(tree, full, n, n + 1), "shared geometry revalidates each palette");
		tree.Count = 64;
		// Leave through the destructor, as on early exit before explicit commit.
	}
	result |= check(!memcmp(actual.data(), expected.data(), bytes), "unwind completes all deferred writes");

	// Keep scheduling latency out of correctness tests. The cancellation
	// case uses an explicit write boundary rather than a wall-clock race.
	constexpr unsigned testTimeout = 10000;
	constexpr unsigned cancelAfterFirst = 100;
	struct CancellationGate {
		VertexFormatXYZNDUV2 *Output;
		const VertexFormatXYZNDUV2 *Reference;
		unsigned Count;
		std::atomic<bool> Started{false}, Finished{false};
		bool Ready = false, Drained = false;

		void AfterFirst(rts::JobContext &context, VertexFormatXYZNDUV2 *out, unsigned count)
		{
			const bool exact = context.isPhysicalWorkerExecution() && out == Output && count == Count &&
				!memcmp(out, Reference, Count * sizeof(*out));
			Started.store(true, std::memory_order_release);
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
			while (!context.isCancellationRequested()) {
				if (std::chrono::steady_clock::now() >= deadline) return;
				std::this_thread::yield();
			}
			// A late write in the worker's own span must precede serial replay.
			out[0].diffuse ^= 0xffffffffu;
			Finished.store(exact, std::memory_order_release);
		}

		void WaitForFirst()
		{
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			while (!Started.load(std::memory_order_acquire)) {
				if (std::chrono::steady_clock::now() >= deadline) return;
				std::this_thread::yield();
			}
			Ready = true;
		}

		void BeforeReplay(const rts::JobGroup &group)
		{
			if (!group.isComplete() || !group.wasCancelled() ||
				!Finished.load(std::memory_order_acquire)) return;
			// Item two belongs to the same worker. It must still be untouched.
			const auto *next = reinterpret_cast<const unsigned char *>(Output + Count + 1);
			Drained = Output[0].diffuse == (Reference[0].diffuse ^ 0xffffffffu) &&
				std::all_of(next, next + Count * sizeof(*Output), [](unsigned char b) { return b == 0xa5; });
		}
	};
	auto compare = [&](unsigned rounding, unsigned fault) {
		const unsigned control = clean | rounding;
		_mm_setcsr(control);
		memset(actual.data(), 0xa5, bytes);
		memset(expected.data(), 0xa5, bytes);
		Batch page(true, actual.data() + 1, capacity);
		bool queued = true;
		for (unsigned i = 0; i < meshes; ++i) {
			const unsigned mask = (i / 16) % 8;
			const SkinInputs src = {positions, normals, links, mask & 1 ? uv : nullptr,
				mask & 2 ? uv2 : nullptr, mask & 4 ? colors : nullptr};
			tree.Bones[63][0].W = float(i);
			// Mutate in place after earlier admissions at these same addresses.
			switch (i % 16) {
				case 1: positions[n - 1].Y = float(i); break;
				case 2: normals[7].Y = float(i); break;
				case 3: links[19] ^= 4; break;
				case 4: uv[37].X = float(i); break;
				case 5: uv2[38].Y = float(i); break;
				case 6: colors[17] ^= 0x80000000u; break;
			}
			const unsigned offset = (n + 1) * i;
			queued &= TryPackSerialSkin(tree, src, n, expected.data() + 1 + offset);
			queued &= page.Queue(tree, src, n, offset);
		}
		const unsigned flags = _mm_getcsr() & _MM_EXCEPT_MASK;
		result |= check(queued, "all eligible short skins fit the batch");
		tree.Bones[63][0].W = -512;
		positions[n - 1].Y = -333;
		const auto before = jobs.metrics();
		CancellationGate gate{actual.data() + 1, expected.data() + 1, n};
#if defined(RTS_BUILD_CORE_EXTRAS)
		if (fault && fault != cancelAfterFirst) {
			rts_job_system_set_test_fault(fault, fault == 4 ? 1 : 2);
		}
#endif
		_mm_setcsr(control | _MM_EXCEPT_INVALID);
		const auto outcome = fault == cancelAfterFirst ? page.Finish(testTimeout, &gate) : page.Finish(testTimeout);
		const unsigned after = _mm_getcsr();
#if defined(RTS_BUILD_CORE_EXTRAS)
		rts_job_system_set_test_fault(0, 0);
#endif
		const auto submitted = jobs.metrics().submittedJobCount - before.submittedJobCount;
		if (fault == cancelAfterFirst)
			result |= check(gate.Ready && gate.Drained, "cancel after first packed item, drain before replay");
		result |= check(fault ? outcome == Batch::Fallback :
			(outcome == Batch::Parallel && submitted > 0 && submitted <= 3),
			"skin jobs use bounded fanout and replay on scheduler rejection or cancellation");
		result |= check((after & ~_MM_EXCEPT_MASK) == control &&
			(after & (_MM_EXCEPT_INVALID | flags)) == (_MM_EXCEPT_INVALID | flags),
			"skin workers preserve owner controls and accumulated status");
		result |= check(!jobs.outstandingJobCount() && !memcmp(actual.data(), expected.data(), bytes),
			"joined page matches the serial writer including gaps and guards");
	};
	for (unsigned rounding : {_MM_ROUND_NEAREST, _MM_ROUND_DOWN, _MM_ROUND_UP, _MM_ROUND_TOWARD_ZERO})
		compare(rounding, 0);
	compare(_MM_ROUND_UP, cancelAfterFirst);
#if defined(RTS_BUILD_CORE_EXTRAS)
	for (unsigned fault : {4u, 5u, 6u}) compare(_MM_ROUND_UP, fault);
#endif
	// Non-gating cost comparison for one page of repeated infantry-sized
	// geometry. Include snapshot creation, dispatch and completion in the batch.
	_mm_setcsr(clean);
	using Clock = std::chrono::steady_clock;
	const unsigned size = 192, instances = 256, repeats = 11;
	tree.Count = 24;
	for (unsigned i = 0; i < size; ++i) links[i] = static_cast<unsigned short>(i / 8);
	const SkinInputs single = {positions, normals, links, uv, nullptr, nullptr};
	actual.resize(size * instances);
	expected.resize(size * instances);
	double timings[2][repeats];
	unsigned parallelPages = 0;
	for (unsigned run = 0; run <= repeats; ++run) {
		for (unsigned order = 0; order < 2; ++order) {
			const bool parallel = ((run + order) & 1) != 0;
			auto *dst = parallel ? actual.data() : expected.data();
			const auto start = Clock::now();
			Batch page(parallel, dst, size * instances);
			for (unsigned i = 0; i < instances; ++i) {
				tree.Bones[0][0].W = float(i + run);
				if (!parallel || !page.Queue(tree, single, size, i * size))
					TryPackSerialSkin(tree, single, size, dst + i * size);
			}
			if (page.Finish(testTimeout) == Batch::Parallel) ++parallelPages;
			const auto end = Clock::now();
			if (run) timings[parallel][run - 1] = std::chrono::duration<double, std::micro>(end - start).count();
		}
		result |= check(!memcmp(actual.data(), expected.data(), actual.size() * sizeof(actual[0])),
			"repeated model page matches fused sequential packing");
	}
	for (auto &samples : timings) std::sort(samples, samples + repeats);
	printf("Skin batch fixture: 49152 vertices, median serial %.1f us, batch %.1f us, parallel pages %u/%u\n",
		timings[0][repeats / 2], timings[1][repeats / 2], parallelPages, repeats + 1);
	_mm_setcsr(saved);
	return result;
}

int retainedSkinParity()
{
	using Cache = rts::render::NativeSkinReuse<744>;
	Cache cache;
	alignas(256) unsigned char owners[256];
	Vector3 positions[4], normals[4];
	Vector2 first[4], second[4];
	unsigned short links[] = {0, 1, 1, 0};
	unsigned colors[] = {0xff77aacc, 0xff000000, 0x00220011, 0xffffffff};
	for (int i = 0; i < 4; ++i) {
		positions[i].Set(i * 1.07f, -0.0f, 0.5f);
		normals[i].Set(0.3f, -0.31f, 0.91f);
		first[i] = Vector2(0.0f, 0.718f);
		second[i] = Vector2(0.317f, -0.13f);
	}
	rts::render::SkinInputs inputs = {positions, normals, links, first, second, colors};
	unsigned char packed[4 * Cache::PackedSize], dst[sizeof(packed) + 2];
	for (unsigned i = 0; i < sizeof(packed); ++i) packed[i] = static_cast<unsigned char>(i * 31);
	memset(dst, 0xa5, sizeof(dst));
	const unsigned saved = _mm_getcsr();
	const unsigned mode = (saved | _MM_MASK_MASK) & ~_MM_ROUND_MASK;
	_mm_setcsr(mode);
	int result = 0;
	rts::animation::AppliedTreePose pose;
	TestRawPivot pivots[2];
	pivots[1].Parent = &pivots[0];
	pose.Record(nullptr, 0, pivots, 2);
	const auto id = pose.ResultId();
	pose.Invalidate();
	result |= check(id && !pose.ResultId(), "invalidated skin pose has no identity");
	pose.Record(nullptr, 0, pivots, 2);
	result |= check(pose.ResultId() && pose.ResultId() != id, "republished skin pose gets new identity");
	auto probe = [&]() { return cache.Probe(owners, id, 4, inputs, dst + 1); };
	result |= check(probe() == Cache::Bypass && probe() == Cache::Capture, "admit repeated pose only");
	cache.Store(owners, id, 4, inputs, packed);
	result |= check(probe() == Cache::Restored && !memcmp(packed, dst + 1, sizeof(packed)) &&
		dst[0] == 0xa5 && dst[sizeof(dst) - 1] == 0xa5, "packed skin restore writes exact range");
	// Original pointers stay unchanged. A single altered byte in any stream
	// must fall back without touching the destination.
	unsigned char *ends[] = {
		reinterpret_cast<unsigned char *>(positions + 4) - 1,
		reinterpret_cast<unsigned char *>(normals + 4) - 1,
		reinterpret_cast<unsigned char *>(links + 4) - 1,
		reinterpret_cast<unsigned char *>(first + 4) - 1,
		reinterpret_cast<unsigned char *>(second + 4) - 1,
		reinterpret_cast<unsigned char *>(colors + 4) - 1
	};
	for (auto end : ends) {
		*end ^= 1;
		dst[1] = 0xa5;
		result |= check(probe() == Cache::Capture && dst[1] == 0xa5, "in-place skin stream mutation");
		*end ^= 1;
	}
	inputs.UV0 = nullptr;
	result |= check(probe() == Cache::Capture, "UV stream presence change");
	inputs.UV0 = first;
	result |= check(cache.Probe(owners, id, 3, inputs, dst + 1) == Cache::Capture, "skin count change");
	_mm_setcsr(mode | _MM_ROUND_UP);
	result |= check(probe() == Cache::Capture, "skin computation mode change");
	_mm_setcsr(mode);
	// Each record takes 360 bytes. The third leaves a 24-byte suffix
	// unused and overwrites only record one. Record two ends at the wrap.
	for (int slot = 1; slot <= 2; ++slot) {
		void *owner = owners + 32 * slot;
		cache.Probe(owner, id, 4, inputs, dst + 1);
		cache.Probe(owner, id, 4, inputs, dst + 1);
		cache.Store(owner, id, 4, inputs, packed);
	}
	result |= check(probe() == Cache::Capture &&
		cache.Probe(owners + 32, id, 4, inputs, dst + 1) == Cache::Restored, "skin cache wrap evicts overlaps");
	result |= check(cache.Probe(owners + 32, pose.ResultId(), 4, inputs, dst + 1) == Cache::Capture,
		"changed pose cannot return old packed bytes");
	cache.Clear();
	result |= check(probe() == Cache::Bypass && cache.Probe(owners, 0, 4, inputs, dst + 1) == Cache::Bypass &&
		cache.Probe(owners, id, 1024, inputs, dst + 1) == Cache::Bypass, "reset, missing pose and parallel bypass");
	_mm_setcsr(saved);
	return result;
}

int rawPoseParity()
{
	using namespace rts::animation;
	int result = 0;
	RawPoseSource source;
	TestRawClip clip;
	const unsigned savedMode = _mm_getcsr();
	_mm_setcsr((savedMode | _MM_MASK_MASK) & ~_MM_ROUND_MASK);
	result |= check(!SampleRawPose(clip, source, 2, 0.0f), "unloaded clip bypass");
	source.Loaded();
	result |= check(!SampleRawPose(clip, source, 1, 0.0f) &&
		!SampleRawPose(clip, source, 65, 0.0f) && !clip.Reads, "raw pose extent bypass");
	for (int pass = 0; pass < 4; ++pass) {
		const int sampled = pass < 2 ? 9 : 64;
		const float scale = (pass + 1) * 0.317f;
		const int reads = clip.Reads;
		const RawPoseSample *samples = SampleRawPose(clip, source, sampled, 2.4375f);
		result |= check(clip.Reads == reads + (pass % 2 ? 0 : 3 * (sampled - 1)),
			"exact repeat hits, larger tree refills");
		if (!samples) {
			result |= check(false, "eligible raw samples");
			break;
		}
		TestRawPivot expected[66], actual[66];
		TestRawClip reference;
		for (int i = 0; i < 66; ++i) {
			TestRawPivot &pivot = expected[i];
			pivot.Parent = &expected[i / 2];
			pivot.IsVisible = (i % 2) == 0;
			pivot.Captured = (i % 7) == pass;
			pivot.BaseTransform[0].Set(0.87f, -0.17f, 0.3f, i * 0.15f);
			pivot.BaseTransform[1].Set(-0.09f, 1.08f, -0.2f, -0.0f);
			pivot.BaseTransform[2].Set(0.001f, 0.05f, -0.9031f, -1.717f);
			pivot.Transform = Matrix3D(true);
			pivot.Transform.Set_Translation(Vector3(pass * -17.09f, 0.0f, 2.1f));
			actual[i] = pivot;
			actual[i].Parent = &actual[i / 2];
			if (!i) continue;
			Matrix3D::Multiply(pivot.Parent->Transform, pivot.BaseTransform, &pivot.Transform);
			if (i < sampled) {
				Vector3 translation;
				Quaternion q;
				Matrix3D rotation;
				reference.Get_Translation(translation, i, 2.4375f);
				pivot.Transform.Translate(translation * scale);
				reference.Get_Orientation(q, i, 2.4375f);
				Build_Matrix3D(q, rotation);
				pivot.Transform.postMul(rotation);
				pivot.IsVisible = reference.Get_Visibility(i, 2.4375f);
			}
			if (pivot.Captured) {
				pivot.Capture_Update();
				pivot.IsVisible = true;
			}
		}
		ApplyRawPose(actual, 66, scale, samples, sampled);
		for (int i = 0; i < 66; ++i)
			result |= check(expected[i].IsVisible == actual[i].IsVisible &&
				!memcmp(&expected[i].Transform, &actual[i].Transform, sizeof(Matrix3D)),
				"raw pose transform and visibility match through captured descendants");
	}
	clip.Reads = 0;
	SampleRawPose(clip, source, 2, 0.0f);
	SampleRawPose(clip, source, 2, -0.0f);
	result |= check(clip.Reads == 6, "phase key distinguishes signed zero");
	_mm_setcsr((_mm_getcsr() & ~_MM_ROUND_MASK) | _MM_ROUND_DOWN);
	SampleRawPose(clip, source, 2, -0.0f);
	result |= check(clip.Reads == 9, "raw pose floating-point mode change");
	_mm_setcsr((_mm_getcsr() & ~_MM_EXCEPT_MASK) & ~_MM_MASK_INVALID);
	result |= check(!SampleRawPose(clip, source, 2, -0.0f), "unmasked exceptions bypass");
	_mm_setcsr((savedMode | _MM_MASK_MASK) & ~_MM_ROUND_MASK);
	source.Invalidate();
	result |= check(!SampleRawPose(clip, source, 2, 0.0f), "writable channel escape bypass");
	// Force a set collision on the same clip object and phase.
	for (int reload = 1; reload <= 32; ++reload) source.Loaded();
	clip.Offset = 42.0f;
	const RawPoseSample *reloaded = SampleRawPose(clip, source, 2, 0.0f);
	result |= check(reloaded && reloaded[1].Translation.X == 42.0f, "reload never aliases a prior clip");
	RawPoseSource sources[5];
	TestRawClip clips[5];
	for (int i = 0; i < 5; ++i) {
		for (int j = 0; j < 32; ++j) sources[i].Loaded();
		clips[i].Offset = float(i + 1);
	}
	for (int pass = 0; pass < 2; ++pass) {
		for (int i = 0; i < 4; ++i) {
			const auto *keys = SampleRawPose(clips[i], sources[i], 4, 0.375f);
			result |= check(keys && keys[1].Translation.X == clips[i].Offset + 0.375f &&
				clips[i].Reads == 9, "four formerly colliding full pose keys coexist");
		}
	}
	SampleRawPose(clips[4], sources[4], 4, 0.375f);
	const auto *again = SampleRawPose(clips[0], sources[0], 4, 0.375f);
	result |= check(again && again[1].Translation.X == 1.375f && clips[0].Reads == 18,
		"evicted pose refills from the original clip without cross-model reuse");
	_mm_setcsr(savedMode);
	return result;
}
#endif

int skinRunParity()
{
	// Compare against the two original WWMath calls, including untouched
	// sentinels on both sides of runs at every possible XYZ alignment.
	const int capacity = 1040;
	Vector3 vertices[capacity], normals[capacity];
	Vector3 expectedVertices[capacity], expectedNormals[capacity];
	Vector3 actualVertices[capacity], actualNormals[capacity];
	for (int i = 0; i < capacity; ++i) {
		vertices[i].Set((i - 373) * 0.0773f, (i % 101) * -1.005f, (i % 43) * 0.091f);
		normals[i].Set((i % 17) * -0.031f, 0.11f, (i % 13) * 0.0413f);
		if (i % 7 == 0) normals[i].Set(-0.0f, -0.0f, -0.0f);
	}
	Matrix3D matrix;
	matrix[0].Set(0.77f, 0.13f, 0.317f, -0.0f);
	matrix[1].Set(-0.317f, 0.95f, -0.17f, 163.125f);
	matrix[2].Set(0.03f, -0.91f, -1.3f, -17.3333f);
	Matrix3D rotation = matrix;
	rotation.Set_Translation(Vector3(0.0f, 0.0f, 0.0f));
	const int counts[] = {-1, 0, 1, 2, 3, 4, 5, 7, 8, 15, 16, 17, 37, 255, 1023, 1024};
	for (int start = 1; start <= 4; ++start) {
		for (unsigned test = 0; test < sizeof(counts) / sizeof(counts[0]); ++test) {
			const int count = counts[test];
			const int length = (count > 0 ? count : 0) + 2;
			for (int slot = start - 1; slot < start - 1 + length; ++slot) {
				expectedVertices[slot] = actualVertices[slot] = Vector3(17.0f, -35.0f, 1.0f);
				expectedNormals[slot] = actualNormals[slot] = Vector3(-9.0f, 21.0f, 10.0f);
			}
			VectorProcessorClass::Transform(expectedVertices + start, vertices + start, matrix, count);
			VectorProcessorClass::Transform(expectedNormals + start, normals + start + 1, rotation, count);
			VectorProcessorClass::Transform_Skin(actualVertices + start, actualNormals + start,
				vertices + start, normals + start + 1, matrix, count);
			if (memcmp(expectedVertices + start - 1, actualVertices + start - 1, length * sizeof(Vector3)) ||
				memcmp(expectedNormals + start - 1, actualNormals + start - 1, length * sizeof(Vector3))) {
				fprintf(stderr, "FAIL: skin run differs at offset %d, count %d\n", start, count);
				return 1;
			}
		}
	}
	return 0;
}

rts::SkinningMatrix flatten(const Matrix3D &matrix)
{
	rts::SkinningMatrix result;
	for (unsigned row = 0; row != 3; ++row)
		for (unsigned column = 0; column != 4; ++column)
			result.row[row][column] = matrix[row][column];
	return result;
}

Matrix3D expand(const rts::SkinningMatrix &matrix)
{
	Matrix3D result;
	for (unsigned row = 0; row != 3; ++row)
		for (unsigned column = 0; column != 4; ++column)
			result[row][column] = matrix.row[row][column];
	return result;
}

bool equalVector(const rts::SkinningVector &a, const rts::SkinningVector &b)
{
	return memcmp(&a.x, &b.x, sizeof(float)) == 0 &&
		memcmp(&a.y, &b.y, sizeof(float)) == 0 && memcmp(&a.z, &b.z, sizeof(float)) == 0;
}

bool equalVertices(const std::vector<rts::SkinnedVertex> &a,
	const std::vector<rts::SkinnedVertex> &b, bool normals)
{
	if (a.size() != b.size()) return false;
	for (unsigned index = 0; index != a.size(); ++index)
		if (!equalVector(a[index].position, b[index].position) ||
			(normals && !equalVector(a[index].normal, b[index].normal))) return false;
	return true;
}

bool equalPose(const std::vector<rts::PoseTransform> &a,
	const std::vector<rts::PoseTransform> &b)
{
	if (a.size() != b.size()) return false;
	for (unsigned index = 0; index != a.size(); ++index)
		if (memcmp(&a[index].transform, &b[index].transform, sizeof(rts::SkinningMatrix)) != 0 ||
			a[index].visible != b[index].visible) return false;
	return true;
}

void makeVertices(unsigned count, std::vector<rts::SkinningVertex> &vertices,
	std::vector<rts::SkinningMatrix> &bones)
{
	bones.resize(257);
	for (unsigned boneIndex = 0; boneIndex != bones.size(); ++boneIndex)
	{
		Matrix3D matrix(true);
		matrix[0][0] = 0.96f; matrix[0][1] = -0.28f;
		matrix[1][0] = 0.28f; matrix[1][1] = 0.96f;
		matrix[2][2] = boneIndex % 3 == 0 ? -0.75f : 1.125f;
		matrix.Set_Translation(Vector3(static_cast<float>(boneIndex) * 0.031f,
			static_cast<float>(boneIndex % 11) * -2.125f, 7.123456f));
		bones[boneIndex] = flatten(matrix);
	}
	vertices.resize(count);
	for (unsigned index = 0; index != count; ++index)
	{
		rts::SkinningVertex &vertex = vertices[index];
		vertex.position.x = static_cast<float>(static_cast<int>(index % 193) - 96) * 0.019f;
		vertex.position.y = static_cast<float>(index % 71) * 0.413f;
		vertex.position.z = static_cast<float>(index % 97) * -0.153f;
		vertex.normal.x = 0.3f;
		vertex.normal.y = index % 2 ? -0.8f : 0.8f;
		vertex.normal.z = 0.1234567f;
		// Include both long runs and interleaved bone links.
		vertex.bone = (index < count / 2 ? index / 37 : index * 17) % static_cast<unsigned>(bones.size());
	}
}

void legacySkin(const std::vector<rts::SkinningVertex> &vertices,
	const std::vector<rts::SkinningMatrix> &bones, std::vector<rts::SkinnedVertex> &output)
{
	output.resize(vertices.size());
	for (unsigned index = 0; index != vertices.size(); ++index)
	{
		Matrix3D matrix = expand(bones[vertices[index].bone]);
		const rts::SkinningVertex &vertex = vertices[index];
		Vector3 position(vertex.position.x, vertex.position.y, vertex.position.z), transformed;
		Matrix3D::Transform_Vector(matrix, position, &transformed);
		output[index].position.x = transformed.X;
		output[index].position.y = transformed.Y;
		output[index].position.z = transformed.Z;
		matrix.Set_Translation(Vector3(0.0f, 0.0f, 0.0f));
		Vector3 normal(vertex.normal.x, vertex.normal.y, vertex.normal.z);
		matrix.mulVector3Array(&normal, &transformed, 1);
		output[index].normal.x = transformed.X;
		output[index].normal.y = transformed.Y;
		output[index].normal.z = transformed.Z;
	}
}

void makePose(unsigned count, bool chain, std::vector<rts::PoseBone> &bones)
{
	bones.resize(count);
	for (unsigned index = 0; index != count; ++index)
	{
		rts::PoseBone &bone = bones[index];
		bone.parent = index == 0 ? 0 : (chain ? index - 1 : (index - 1) / 8);
		Matrix3D base(true), rotation(true);
		base[0][1] = 0.01234567f;
		base.Set_Translation(Vector3(0.003f * static_cast<float>(index % 11), -0.119f, 0.2111f));
		rotation[0][0] = 0.96f; rotation[0][1] = -0.28f;
		rotation[1][0] = 0.28f; rotation[1][1] = 0.96f;
		bone.base = flatten(base);
		bone.rotation = flatten(rotation);
		bone.translation.x = 0.1777f;
		bone.translation.y = -0.12777f;
		bone.translation.z = 0.00443f;
		bone.translate = index % 5 != 0;
		bone.rotate = index % 7 != 0;
		bone.visible = index % 3 != 0;
	}
}

void legacyPose(const std::vector<rts::PoseBone> &bones,
	const rts::SkinningMatrix &root, std::vector<rts::PoseTransform> &output)
{
	output.resize(bones.size());
	if (bones.empty()) return;
	output[0].transform = root;
	output[0].visible = true;
	for (unsigned index = 1; index != bones.size(); ++index)
	{
		const rts::PoseBone &bone = bones[index];
		Matrix3D matrix, parent = expand(output[bone.parent].transform), base = expand(bone.base);
		Matrix3D::Multiply(parent, base, &matrix);
		if (bone.translate) matrix.Translate(Vector3(bone.translation.x, bone.translation.y, bone.translation.z));
		if (bone.rotate) matrix.postMul(expand(bone.rotation));
		output[index].transform = flatten(matrix);
		output[index].visible = bone.visible;
	}
}

int scratchReuse()
{
#if !defined(_MSC_VER) || _MSC_VER >= 1300
	int result = 0;
	rts::JobSystem &jobs = rts::JobSystem::instance();
	rts::JobSystemConfig config = rts::JobSystem::startupConfig();
	config.workerCount = 4;
	config.queueCapacity = 8192;
	result |= check(jobs.start(config), "start reusable scratch fixture");
	unsigned warmedCapacity = 0, warmedAllocations = 0;
	{
		rts::SkinningScratchLease lease;
		result |= check(lease.prepareSkin(1024, 65), "initial owner scratch allocation");
		if (!lease.vertices()) { jobs.shutdown(); return 1; }
		rts::SkinningVertex *oldVertices = lease.vertices();
		oldVertices[0].position.x = 9876.0f;
#if defined(RTS_BUILD_CORE_EXTRAS)
		rts_skinning_set_test_fault(4, 1);
		result |= check(!lease.prepareSkin(262144, 16384) && lease.vertices() == oldVertices &&
			lease.vertices()[0].position.x == 9876.0f, "growth failure preserves previous lease storage transactionally");
		rts_skinning_set_test_fault(0, 0);
#endif
		result |= check(lease.prepareSkin(262144, 16384), "warm bounded cross-model high-water scratch");
		warmedCapacity = lease.capacityBytes();
		warmedAllocations = lease.allocationCount();
		rts::SkinningVertex *ownedVertices = lease.vertices();
		result |= check(warmedCapacity <= 32u * 1024u * 1024u && !lease.prepareSkin(262145, 65) &&
			!lease.preparePose(16385), "owner scratch enforces byte and element budgets");
		rts::SkinningScratchLease nested;
		result |= check(!nested.prepareSkin(1024, 65), "nested owner lease cannot alias in-flight scratch");
		bool threadIsolation = false;
		std::thread otherOwner([&]() {
			const bool rejectedForeign = !lease.prepareSkin(1024, 65) && lease.vertices() == 0;
			rts::SkinningScratchLease independent;
			threadIsolation = rejectedForeign && independent.prepareSkin(1024, 65) &&
				independent.vertices() != ownedVertices;
		});
		otherOwner.join();
		result |= check(threadIsolation, "foreign owners reject another lease and get independent scratch");
	}
	std::vector<rts::SkinningVertex> vertices;
	std::vector<rts::SkinningMatrix> matrices;
	makeVertices(4096, vertices, matrices);
	std::vector<rts::SkinnedVertex> expected, actual(vertices.size());
	legacySkin(vertices, matrices, expected);
	std::vector<rts::PoseBone> pose;
	makePose(129, false, pose);
	const rts::SkinningMatrix root = flatten(Matrix3D(true));
	std::vector<rts::PoseTransform> expectedPose, actualPose(pose.size());
	legacyPose(pose, root, expectedPose);
	for (unsigned frame = 0; frame != 16; ++frame)
	{
		rts::SkinningScratchLease lease;
		result |= check(lease.prepareSkin(static_cast<unsigned>(vertices.size()), static_cast<unsigned>(matrices.size())), "reuse skin snapshot lease");
		memcpy(lease.vertices(), &vertices[0], vertices.size() * sizeof(rts::SkinningVertex));
		memcpy(lease.matrices(), &matrices[0], matrices.size() * sizeof(rts::SkinningMatrix));
		rts::SkinningOptions options;
		options.scratch = &lease;
		options.minimumGrain = 16;
		result |= check(rts::SkinningCompleted(rts::SkinVertices(lease.vertices(), static_cast<unsigned>(vertices.size()),
			lease.matrices(), static_cast<unsigned>(matrices.size()), true, lease.skinOutput(), options)), "leased skin kernel completes");
		memcpy(&actual[0], lease.skinOutput(), actual.size() * sizeof(rts::SkinnedVertex));
		result |= check(equalVertices(expected, actual, true), "reused cross-model skin buffers retain oracle parity");
		result |= check(lease.preparePose(static_cast<unsigned>(pose.size())), "reuse arena for another hierarchy");
		memcpy(lease.poseBones(), &pose[0], pose.size() * sizeof(rts::PoseBone));
		result |= check(rts::SkinningCompleted(rts::EvaluatePose(lease.poseBones(), static_cast<unsigned>(pose.size()),
			root, lease.poseOutput(), options)), "leased pose kernel completes");
		memcpy(&actualPose[0], lease.poseOutput(), actualPose.size() * sizeof(rts::PoseTransform));
		result |= check(equalPose(expectedPose, actualPose), "reused hierarchy schedule retains oracle parity");
		result |= check(lease.capacityBytes() == warmedCapacity && lease.allocationCount() == warmedAllocations,
			"stable-size frames allocate no new snapshot/staging/schedule arena");
	}
	jobs.shutdown();
	return result;
#else
	return 0;
#endif
}

int parity(unsigned workerCount)
{
	int result = 0;
	rts::JobSystem &jobs = rts::JobSystem::instance();
	jobs.shutdown();
	rts::JobSystemConfig config = rts::JobSystem::startupConfig();
	config.workerCount = workerCount;
	config.queueCapacity = 8192;
	result |= check(jobs.start(config), "start parity worker configuration");
	const unsigned counts[] = { 0, 1, 31, 1025, 262144 };
	for (unsigned skinTest = 0; skinTest != sizeof(counts) / sizeof(counts[0]); ++skinTest)
	{
		std::vector<rts::SkinningVertex> vertices;
		std::vector<rts::SkinningMatrix> bones;
		std::vector<rts::SkinnedVertex> expected, serial(counts[skinTest]), parallel(counts[skinTest]);
		makeVertices(counts[skinTest], vertices, bones);
		legacySkin(vertices, bones, expected);
		rts::SkinningOptions options;
		options.parallel = false;
		result |= check(rts::SkinningCompleted(rts::SkinVertices(vertices.empty() ? 0 : &vertices[0], counts[skinTest],
			&bones[0], static_cast<unsigned>(bones.size()), true, serial.empty() ? 0 : &serial[0], options)), "serial skin completes");
		result |= check(equalVertices(expected, serial, true), "serial skin bit parity with WWMath position/normal transform");
		options.parallel = true;
		rts::SkinningMetrics metrics;
		result |= check(rts::SkinningCompleted(rts::SkinVertices(vertices.empty() ? 0 : &vertices[0], counts[skinTest],
			&bones[0], static_cast<unsigned>(bones.size()), true, parallel.empty() ? 0 : &parallel[0], options, &metrics)), "parallel skin completes");
		result |= check(equalVertices(expected, parallel, true), "parallel skin bit parity including unsorted bone links");
#if !defined(_MSC_VER) || _MSC_VER >= 1300
		if (counts[skinTest] >= 1025 && jobs.workerCount() > 1)
			result |= check(metrics.submittedJobs > 1, "large skin executes multiple jobs");
#else
		result |= check(metrics.submittedJobs == 0, "VC6 retains the serial reference lane");
#endif
		if (!vertices.empty())
		{
			parallel[0].normal.x = 9876.0f;
			result |= check(rts::SkinningCompleted(rts::SkinVertices(&vertices[0], counts[skinTest], &bones[0],
				static_cast<unsigned>(bones.size()), false, &parallel[0], options)), "position-only skin completes");
			result |= check(equalVertices(expected, parallel, false) && parallel[0].normal.x == 9876.0f,
				"position-only path preserves normal destination");
		}
	}
	const unsigned poseCounts[] = { 0, 1, 19, 129, 4097 };
	Matrix3D rootMatrix(true);
	rootMatrix.Set_Translation(Vector3(123.987f, -35.03f, 0.01f));
	const rts::SkinningMatrix root = flatten(rootMatrix);
	for (unsigned poseTest = 0; poseTest != sizeof(poseCounts) / sizeof(poseCounts[0]); ++poseTest)
	{
		std::vector<rts::PoseBone> bones;
		makePose(poseCounts[poseTest], false, bones);
		std::vector<rts::PoseTransform> expected, serial(bones.size()), parallel(bones.size());
		legacyPose(bones, root, expected);
		rts::SkinningOptions options;
		options.minimumGrain = 16;
		options.parallel = false;
		result |= check(rts::SkinningCompleted(rts::EvaluatePose(bones.empty() ? 0 : &bones[0], poseCounts[poseTest], root,
			serial.empty() ? 0 : &serial[0], options)), "serial pose completes");
		result |= check(equalPose(expected, serial), "serial pose matches legacy multiply/translate/postMul rounding");
		options.parallel = true;
		result |= check(rts::SkinningCompleted(rts::EvaluatePose(bones.empty() ? 0 : &bones[0], poseCounts[poseTest], root,
			parallel.empty() ? 0 : &parallel[0], options)), "parallel pose completes");
		result |= check(equalPose(expected, parallel), "parallel hierarchy preserves all parent dependencies and visibility");
	}
	std::vector<rts::PoseBone> chain;
	makePose(1024, true, chain);
	std::vector<rts::PoseTransform> chainExpected, chainActual(chain.size());
	legacyPose(chain, root, chainExpected);
	rts::SkinningOptions chainOptions;
	chainOptions.minimumGrain = 16;
	result |= check(rts::EvaluatePose(&chain[0], static_cast<unsigned>(chain.size()), root, &chainActual[0], chainOptions) == rts::SKINNING_SERIAL,
		"narrow hierarchy avoids a serialized chain of tiny jobs");
	result |= check(equalPose(chainExpected, chainActual), "deep-chain matrix order matches legacy");
	printf("Skinning parity: requested workers=%u actual=%u\n", workerCount, jobs.workerCount());
	jobs.shutdown();
	return result;
}

int failurePaths()
{
	int result = 0;
	rts::JobSystem &jobs = rts::JobSystem::instance();
	rts::JobSystemConfig config = rts::JobSystem::startupConfig();
	config.workerCount = 4;
	config.queueCapacity = 8192;
	result |= check(jobs.start(config), "start failure tests");
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	if (jobs.workerCount() > 1) result |= batchSkinParity();
#endif
	std::vector<rts::SkinningVertex> vertices;
	std::vector<rts::SkinningMatrix> bones;
	makeVertices(65536, vertices, bones);
	std::vector<rts::SkinnedVertex> expected, output(vertices.size());
	legacySkin(vertices, bones, expected);
	rts::SkinningOptions options;
	options.maximumScratchBytes = 1;
	result |= check(rts::SkinningCompleted(rts::SkinVertices(&vertices[0], static_cast<unsigned>(vertices.size()),
		&bones[0], static_cast<unsigned>(bones.size()), true, &output[0], options)), "scratch-budget fallback completes");
	result |= check(equalVertices(expected, output, true), "scratch-budget fallback is exact");
	options.maximumScratchBytes = 16 * 1024 * 1024;
	output[0].position.x = 9876.0f;
	const unsigned savedLink = vertices.back().bone;
	vertices.back().bone = static_cast<unsigned>(bones.size());
	result |= check(rts::SkinVertices(&vertices[0], static_cast<unsigned>(vertices.size()), &bones[0],
		static_cast<unsigned>(bones.size()), true, &output[0], options) == rts::SKINNING_INVALID_INPUT && output[0].position.x == 9876.0f,
		"invalid late bone link cannot partially publish");
	vertices.back().bone = savedLink;
	std::vector<rts::PoseBone> pose;
	makePose(4097, false, pose);
	const rts::SkinningMatrix root = flatten(Matrix3D(true));
	std::vector<rts::PoseTransform> poseExpected, poseOutput(pose.size());
	legacyPose(pose, root, poseExpected);
	poseOutput[0].transform.row[0][0] = 9876.0f;
	const unsigned savedParent = pose.back().parent;
	pose.back().parent = static_cast<unsigned>(pose.size()) - 1;
	result |= check(rts::EvaluatePose(&pose[0], static_cast<unsigned>(pose.size()), root, &poseOutput[0], options) == rts::SKINNING_INVALID_INPUT &&
		poseOutput[0].transform.row[0][0] == 9876.0f, "cyclic/forward parent rejected before publication");
	pose.back().parent = savedParent;
	options.minimumGrain = 16;
	options.maximumScratchBytes = 1;
	result |= check(rts::SkinningCompleted(rts::EvaluatePose(&pose[0], static_cast<unsigned>(pose.size()), root, &poseOutput[0], options)) &&
		equalPose(poseExpected, poseOutput), "pose schedule allocation budget uses exact serial fallback");
	options.maximumScratchBytes = 16 * 1024 * 1024;
	rts::JobGroup cancellation = jobs.createGroup();
	jobs.cancel(cancellation);
	options.cancellationGroup = &cancellation;
	output[0].position.x = 9876.0f;
	result |= check(rts::SkinVertices(&vertices[0], static_cast<unsigned>(vertices.size()), &bones[0],
		static_cast<unsigned>(bones.size()), true, &output[0], options) == rts::SKINNING_CANCELLED && output[0].position.x == 9876.0f,
		"pre-cancelled skin leaves result untouched");
	poseOutput[0].transform.row[0][0] = 9876.0f;
	result |= check(rts::EvaluatePose(&pose[0], static_cast<unsigned>(pose.size()), root, &poseOutput[0], options) == rts::SKINNING_CANCELLED &&
		poseOutput[0].transform.row[0][0] == 9876.0f, "pre-cancelled pose leaves result untouched");
	options.cancellationGroup = 0;
#if (!defined(_MSC_VER) || _MSC_VER >= 1300) && defined(RTS_BUILD_CORE_EXTRAS)
	if (jobs.workerCount() > 1)
	{
		for (unsigned allocationFault = 1; allocationFault <= 3; ++allocationFault)
		{
			rts_skinning_set_test_fault(allocationFault, allocationFault == 2 ? 3 : 1);
			result |= check(rts::SkinVertices(&vertices[0], static_cast<unsigned>(vertices.size()), &bones[0],
				static_cast<unsigned>(bones.size()), true, &output[0], options) == rts::SKINNING_SERIAL_FALLBACK,
				"allocation/partial-submission/execution fault reports fallback");
			result |= check(equalVertices(expected, output, true), "failed skin drains before serial rewrite");
			rts_skinning_set_test_fault(allocationFault, allocationFault == 2 ? 3 : 1);
			result |= check(rts::EvaluatePose(&pose[0], static_cast<unsigned>(pose.size()), root, &poseOutput[0], options) == rts::SKINNING_SERIAL_FALLBACK,
				"pose allocation/partial-submission/execution fault reports fallback");
			result |= check(equalPose(poseExpected, poseOutput), "failed pose drains all dependent jobs before fallback");
		}
		rts_skinning_set_test_fault(0, 0);
		const unsigned runtimeFaults[] = { 4, 5, 6 };
		for (unsigned runtimeFault = 0; runtimeFault != 3; ++runtimeFault)
		{
			rts_job_system_set_test_fault(runtimeFaults[runtimeFault], runtimeFaults[runtimeFault] == 4 ? 1 : 3);
			result |= check(rts::SkinVertices(&vertices[0], static_cast<unsigned>(vertices.size()), &bones[0],
				static_cast<unsigned>(bones.size()), true, &output[0], options) == rts::SKINNING_SERIAL_FALLBACK,
				"runtime group/job/queue fault takes fallback");
			result |= check(equalVertices(expected, output, true), "runtime rejection preserves exact skin result");
		}
		rts_job_system_set_test_fault(0, 0);
		// Hold actual accepted work, cancel externally, then release it. Neither
		// staging nor the cancellation token may be reclaimed before the join.
		rts::JobGroup activeCancellation = jobs.createGroup();
		options.cancellationGroup = &activeCancellation;
		for (unsigned outputIndex = 0; outputIndex != output.size(); ++outputIndex) output[outputIndex].position.x = 9876.0f;
		rts::SkinningResult cancelledResult = rts::SKINNING_INVALID_INPUT;
		rts_job_system_set_test_pause_mask(32);
		std::thread producer([&]() {
			cancelledResult = rts::SkinVertices(&vertices[0], static_cast<unsigned>(vertices.size()), &bones[0],
				static_cast<unsigned>(bones.size()), true, &output[0], options);
		});
		const bool paused = rts_job_system_wait_for_test_pause(32, 5000);
		result |= check(paused, "skin work reaches the active-job cancellation gate");
		jobs.cancel(activeCancellation);
		rts_job_system_release_test_pause(32);
		producer.join();
		rts_job_system_set_test_pause_mask(0);
		result |= check(cancelledResult == rts::SKINNING_CANCELLED, "active cancellation is not reported as success");
		for (unsigned cancelledOutputIndex = 0; cancelledOutputIndex != output.size(); ++cancelledOutputIndex)
			if (output[cancelledOutputIndex].position.x != 9876.0f) { result |= check(false, "cancelled batch cannot publish any range"); break; }
		result |= check(jobs.outstandingJobCount() == 0, "cancelled batch drains before snapshot lifetime ends");
		options.cancellationGroup = 0;
		result |= check(rts::SkinningCompleted(rts::SkinVertices(&vertices[0], static_cast<unsigned>(vertices.size()), &bones[0],
			static_cast<unsigned>(bones.size()), true, &output[0], options)) && equalVertices(expected, output, true),
			"new frame succeeds after cancellation without stale publication");
		rts::JobGroup activePoseCancellation = jobs.createGroup();
		options.cancellationGroup = &activePoseCancellation;
		for (unsigned poseIndex = 0; poseIndex != poseOutput.size(); ++poseIndex)
			poseOutput[poseIndex].transform.row[0][0] = 9876.0f;
		rts_job_system_set_test_pause_mask(32);
		std::thread poseProducer([&]() {
			cancelledResult = rts::EvaluatePose(&pose[0], static_cast<unsigned>(pose.size()), root, &poseOutput[0], options);
		});
		result |= check(rts_job_system_wait_for_test_pause(32, 5000), "pose parent work reaches active cancellation gate");
		jobs.cancel(activePoseCancellation);
		rts_job_system_release_test_pause(32);
		poseProducer.join();
		rts_job_system_set_test_pause_mask(0);
		result |= check(cancelledResult == rts::SKINNING_CANCELLED, "dependent pose cancellation is not success");
		for (unsigned cancelledPoseIndex = 0; cancelledPoseIndex != poseOutput.size(); ++cancelledPoseIndex)
			if (poseOutput[cancelledPoseIndex].transform.row[0][0] != 9876.0f)
				{ result |= check(false, "cancelled pose cannot publish a partial hierarchy"); break; }
		result |= check(jobs.outstandingJobCount() == 0, "pose dependency jobs drained before snapshot lifetime ends");
		options.cancellationGroup = 0;
		result |= check(rts::SkinningCompleted(rts::EvaluatePose(&pose[0], static_cast<unsigned>(pose.size()), root, &poseOutput[0], options)) &&
			equalPose(poseExpected, poseOutput), "pose update recovers cleanly on the next frame");
	}
#endif
	jobs.shutdown();
	return result;
}

int scalingEvidence()
{
#if !defined(_MSC_VER) || _MSC_VER >= 1300
	int result = 0;
	rts::JobSystem &jobs = rts::JobSystem::instance();
	rts::JobSystemConfig config = rts::JobSystem::startupConfig();
	config.workerCount = 8;
	config.queueCapacity = 8192;
	result |= check(jobs.start(config), "start worker scaling fixture");
	std::vector<rts::SkinningVertex> vertices;
	std::vector<rts::SkinningMatrix> bones;
	makeVertices(1048576, vertices, bones);
	std::vector<rts::SkinnedVertex> output(vertices.size());
	rts::SkinningOptions options;
	options.maximumScratchBytes = 32 * 1024 * 1024;
	options.minimumGrain = 32768;
	jobs.resetMetrics();
	for (unsigned repeat = 0; repeat != 4; ++repeat)
		result |= check(rts::SkinningCompleted(rts::SkinVertices(&vertices[0], static_cast<unsigned>(vertices.size()),
			&bones[0], static_cast<unsigned>(bones.size()), true, &output[0], options)), "large scalable skin completes");
	const rts::JobSystemMetrics metrics = jobs.metrics();
	printf("Skinning workers: configured=%u peak-active=%u executed=%llu waits=%llu\n", jobs.workerCount(), metrics.maximumActiveWorkers,
		static_cast<unsigned long long>(metrics.executedJobCount), static_cast<unsigned long long>(metrics.waitCount));
	if (jobs.workerCount() > 2)
		result |= check(metrics.maximumActiveWorkers > 2, "real skin jobs execute beyond two workers");
	jobs.shutdown();
	return result;
#else
	return 0;
#endif
}

int floatingPointParity()
{
#if defined(_WIN32) && (!defined(_MSC_VER) || _MSC_VER >= 1300)
	int result = 0;
	rts::JobSystem &jobs = rts::JobSystem::instance();
	rts::JobSystemConfig config = rts::JobSystem::startupConfig();
	config.workerCount = 4;
	config.queueCapacity = 8192;
	result |= check(jobs.start(config), "start floating-point parity fixture");
	std::vector<rts::SkinningVertex> vertices;
	std::vector<rts::SkinningMatrix> bones;
	makeVertices(65536, vertices, bones);
	vertices[0].position.x = 1.0e-38f;
	vertices[0].position.y = vertices[0].position.z = 0.0f;
	std::vector<rts::SkinnedVertex> expected, output(vertices.size());
	std::vector<rts::PoseBone> pose;
	makePose(4097, false, pose);
	const rts::SkinningMatrix root = flatten(Matrix3D(true));
	std::vector<rts::PoseTransform> poseExpected, poseOutput(pose.size());
	const unsigned savedMxcsr = _mm_getcsr();
#if !defined(_WIN64)
	const unsigned savedControl = _controlfp(0, 0);
	_controlfp(_PC_53 | _RC_DOWN, _MCW_PC | _MCW_RC);
#endif
	// Deliberately differ from the workers' initial mode. Include FTZ so a job
	// cannot merely assume near/default SIMD state from thread creation.
	const unsigned altered = (savedMxcsr & ~0x6000u) | 0x2000u | 0x8000u;
	_mm_setcsr(altered);
	legacySkin(vertices, bones, expected);
	legacyPose(pose, root, poseExpected);
	rts::SkinningOptions options;
	options.minimumGrain = 16;
	result |= check(rts::SkinningCompleted(rts::SkinVertices(&vertices[0], static_cast<unsigned>(vertices.size()), &bones[0],
		static_cast<unsigned>(bones.size()), true, &output[0], options)) && equalVertices(expected, output, true),
		"parallel skin reproduces caller FP control state");
	result |= check(rts::SkinningCompleted(rts::EvaluatePose(&pose[0], static_cast<unsigned>(pose.size()), root, &poseOutput[0], options)) &&
		equalPose(poseExpected, poseOutput), "parallel pose reproduces caller FP control state");
	result |= check((_mm_getcsr() & 0xffc0u) == (altered & 0xffc0u), "owner-help jobs preserve caller SIMD control state");
#if !defined(_WIN64)
	result |= check((_controlfp(0, 0) & (_MCW_PC | _MCW_RC)) == (_PC_53 | _RC_DOWN), "owner-help jobs preserve caller x87 state");
	_controlfp(savedControl, _MCW_PC | _MCW_RC);
#endif
	_mm_setcsr(savedMxcsr);
	jobs.shutdown();
	return result;
#else
	return 0;
#endif
}
}

int main(int argc, char **argv)
{
#if defined(_WIN64)
	if (argc == 3 && !strcmp(argv[1], "--scene-defaults")) {
#if defined(RTS_HAS_SCENE_DEFAULTS) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC) && (defined(_CPPRTTI) || defined(__cpp_rtti))
		return sceneDefaultsParity(argv[2]);
#else
		return 77;
#endif
	}
	if (argc == 2 && !strcmp(argv[1], "--bone-pilot")) {
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		namespace pilot = rts::animation::bone_pilot;
		int result = check(pilot::Current().hints == pilot::Hints::Original &&
			!pilot::Current().stable && !pilot::Current().trace, "bone pilots require the native title");
		rts::performance::UseNativeDefaults() = true;
		const char *hint = std::getenv("RTS_BONES_HINT");
		const auto expected = nativeSettingExpected("RTS_BONES_HINT") ? pilot::Hints::Active :
			hint && !strcmp(hint, "2") ? pilot::Hints::None : pilot::Hints::Original;
		result |= check(pilot::Current().hints == expected &&
			pilot::Current().stable == nativeSettingExpected("RTS_BONES_STABLE") &&
			pilot::Current().trace == rts::performance::IsOne(std::getenv("RTS_BONES_TRACE")),
			"bone settings override native defaults independently and tracing stays opt-in");
		return result | bonePilotParity();
#else
		return 77;
#endif
	}
	if (argc == 3 && !strcmp(argv[1], "--pose-defaults")) {
#if defined(RTS_HAS_SKIN_STREAM)
		return poseDefaultsParity(argv[2]);
#else
		return 77;
#endif
	}
	if (argc == 2 && !strcmp(argv[1], "--pose-equal")) {
#if defined(RTS_HAS_SKIN_STREAM)
		int result = check(!rts::performance::PoseEqualEnabled(), "pose equality requires the native title");
		result |= check(!rts::animation::BaseWalkEnabled(), "base walk requires the native title");
		rts::performance::UseNativeDefaults() = true;
		const char *walk = std::getenv("RTS_BASE_WALK");
		result |= check(rts::animation::BaseWalkEnabled() == (walk && !strcmp(walk, "1")),
			"base walk requires an explicit exact opt-in");
		const bool enabled = nativeSettingExpected("RTS_POSE_EQUAL");
		result |= check(rts::performance::PoseEqualEnabled() == enabled,
			"pose equality respects the title default and explicit overrides");
		const bool avx2 = rts::render::SkinStreamSupported(rts::render::SkinStreamCPU{});
		if (enabled) result |= poseEqualBounds(avx2);
		result |= appliedPoseParity();
		result |= skinGroupLayoutParity(false);
		if (avx2) {
			result |= skinGroupLayoutParity(true);
			result |= skinStreamParity();
		}
		return result;
#else
		return 77;
#endif
	}
	if (argc == 2 && !strcmp(argv[1], "--pose-page")) {
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		return posePageParity();
#else
		return 77;
#endif
	}
	if (argc == 2 && !strcmp(argv[1], "--pose-wide")) {
#if defined(RTS_HAS_POSE_WIDE)
		return widePoseParity();
#else
		return 77;
#endif
	}
	if (argc == 2 && !strcmp(argv[1], "--pose-rows")) {
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		int result = poseRowParity();
		result |= poseHintParity();
		return result;
#else
		return 77;
#endif
	}
	if (argc == 2 && !strcmp(argv[1], "--pose-columns")) {
#if defined(RTS_HAS_POSE_WIDE)
		return poseColumnParity();
#else
		return 77;
#endif
	}
	if (argc == 2 && !strcmp(argv[1], "--pose-pack")) {
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		int result = packedIntervalParity();
		result |= streamedKeyParity();
		result |= packedPoseKeyParity();
		return result;
#else
		return 77;
#endif
	}
	if (argc == 2 && !strcmp(argv[1], "--mesh-visit")) {
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		rts::performance::UseNativeDefaults() = true;
		int result = check(rts::render::MeshVisitEnabled() == nativeSettingExpected("RTS_MESH_VISIT"),
			"mesh visits respect the title default and explicit overrides");
#if defined(_CPPRTTI) || defined(__cpp_rtti)
		struct Owner { virtual ~Owner() = default; } plain;
		const char *mesh = std::getenv("RTS_MESH_VISIT");
		result |= check(rts::animation::PoseVisitsEnabled(plain) ==
			(nativeSettingExpected("RTS_POSE_VISIT") || (mesh && !strcmp(mesh, "1"))),
			"only an explicit mesh request overrides a pose opt-out");
#endif
		return result | hierarchyPublicationParity();
#else
		return 77;
#endif
	}
	if (argc == 2 && !strcmp(argv[1], "--skin-ahead")) {
#if defined(RTS_HAS_SKIN_STREAM)
		return skinAheadParity();
#else
		return 77;
#endif
	}
	if (argc == 3 && !strcmp(argv[1], "--skin-compact")) {
#if defined(RTS_HAS_SKIN_STREAM) && defined(RTS_HAS_POSE_WIDE)
		return skinCompactParity(argv[2]);
#else
		return 77;
#endif
	}
	if (argc == 2 && !strcmp(argv[1], "--skin-groups")) {
#if defined(RTS_HAS_SKIN_STREAM)
		using rts::render::NativeSkinStream;
		int result = check(!NativeSkinStream::GroupsEnabled(), "skin groups require the native title marker");
		rts::performance::UseNativeDefaults() = true;
		const bool groups = std::getenv("RTS_SKIN_GROUPS") ? nativeSettingExpected("RTS_SKIN_GROUPS") :
			nativeSettingExpected("RTS_SKIN_STREAM");
		result |= check(NativeSkinStream::GroupsEnabled() == groups,
			"skin groups respect the stream default and explicit overrides");
		result |= skinGroupLayoutParity(rts::render::SkinStreamSupported(rts::render::SkinStreamCPU{}));
		return result ? result : skinStreamParity();
#else
		return 77;
#endif
	}
	if (argc == 2 && !strcmp(argv[1], "--skin-stream")) {
#if defined(RTS_HAS_SKIN_STREAM)
		const int baseline = packedSkinParity();
		return baseline ? baseline : skinStreamParity();
#else
		return 77;
#endif
	}
	if (argc == 2 && !strcmp(argv[1], "--anim-stream")) {
#if defined(_M_X64) || defined(__x86_64__)
		int streamResult = streamedKeyParity();
		streamResult |= decodedKeyParity();
		streamResult |= packedPoseKeyParity();
		return streamResult;
#else
		return 77;
#endif
	}
#endif
#if defined(_WIN32) && defined(_MSC_VER) && _MSC_VER < 1300 && defined(_M_IX86)
	GameFloatingPointModeGuard gameFloatingPointMode;
#endif
	bool localCapacity = false;
	if (!rts_test::ParseTestCapacityLane(argc, argv, &localCapacity))
	{
		fprintf(stderr, "Usage: core_parallel_skinning_tests "
			"[--local-capacity|--external-qualification]\n");
		return 2;
	}
	rts_test::PrintTestCapacityLane(localCapacity);
	int result = 0;
	result |= skinRunParity();
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	result |= rawPoseParity();
	result |= decodedKeyParity();
	result |= rawArcParity();
	result |= packedPoseKeyParity();
	result |= hierarchyLeafParity();
#if !defined(_M_ARM64EC)
	result |= bonePilotParity();
#endif
	result |= firstBoneChildParity();
	result |= hierarchyPublicationParity();
	result |= appliedPoseParity();
	result |= sparseBasePoseParity();
	result |= retainedSkinParity();
	result |= skinDiscardTailParity();
	result |= packedSkinParity();
#endif
	result |= scratchReuse();
	const unsigned workers[] = { 1, 2, 4, 8, 16, 0 };
	for (unsigned index = 0; index != sizeof(workers) / sizeof(workers[0]); ++index)
	{
		const unsigned effectiveWorkerCount =
			rts_test::ResolveActualWorkerCount(workers[index], localCapacity);
		rts_test::PrintWorkerCountSubstitution("parallel skinning",
			workers[index], effectiveWorkerCount, localCapacity);
		result |= parity(effectiveWorkerCount);
	}
	result |= failurePaths();
	result |= scalingEvidence();
	result |= floatingPointParity();
	return result;
}
