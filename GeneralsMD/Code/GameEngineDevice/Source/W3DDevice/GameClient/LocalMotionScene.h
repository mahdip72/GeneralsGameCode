/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "GameClient/LocalMotionEligibility.h"
#include "GameClient/InGameUI.h"
#include "GameClient/GameClient.h"
#include "GameClient/Shadow.h"
#include "Common/ThingTemplate.h"
#include "Lib/LocalMotionProbe.h"
#include "W3DDevice/GameClient/Module/W3DModelDraw.h"
#include <typeinfo>

namespace rts { namespace local_motion {

// The owner has already classified the scene at the authoritative position.
// Admit only roots whose entire sphere stays inside the frustum. Do not
// touch the visibility lists or anything used to calculate the shroud.
class Scene
{
	struct Saved
	{
		HLodClass *root;
		HLodClass::MotionPose pose;
	};
	std::vector<Saved> saved;
	unsigned admitted = 0;
	CameraClass &camera;
	Probe *probe;
	inline static thread_local Scene *active = nullptr;

	bool interior(const SphereClass &sphere) const
	{
		return CollisionMath::Overlap_Test(camera.Get_Frustum(), sphere) == CollisionMath::INSIDE;
	}

	bool project(Point p, float &x, float &y) const
	{
		Vector3 screen;
		if (camera.Project(screen, Vector3(p.x, p.y, p.z)) != CameraClass::INSIDE_FRUSTUM) return false;
		Int left, top;
		TheTacticalView->getOrigin(&left, &top);
		x = left + (1 + screen.X) * 0.5f * TheTacticalView->getWidth();
		y = top + (1 - screen.Y) * 0.5f * TheTacticalView->getHeight();
		return true;
	}

public:
	inline static thread_local Scene *pending = nullptr;
	explicit Scene(CameraClass &cam) : camera(cam), probe(Trace().active ? &Trace() : nullptr)
	{
		pending = this;
		if (probe) probe->scene();
	}
	Scene(const Scene &) = delete;
	Scene &operator=(const Scene &) = delete;
	~Scene()
	{
		pending = nullptr;
		active = nullptr;
		for (auto &entry : saved)
		{
			unsigned visible;
			const bool restored = entry.root->Restore_Motion_Pose(entry.pose, visible);
			if (probe)
			{
				if (restored) ++probe->current.restored;
				probe->current.visibleRestored += visible;
			}
			entry.root->Release_Ref();
		}
	}

	// Consume the outer world's scope once. A nested reflection, loading
	// screen or extra shader pass cannot borrow the main camera's placement.
	static void take(CameraClass &cam)
	{
		if (!pending || &pending->camera != &cam || ShaderClass::Is_Backface_Culling_Inverted()) return;
		active = pending;
		pending = nullptr;
	}

	// Observe only the exact top-level object in this call. Animation can
	// run callbacks, so resolve the drawable again after normal publication.
	class Watch final : public HLodClass::MotionObserver
	{
		MotionObserver *prior;
		RenderObjClass *target;
		SceneClass *world;
		DrawableID id;
		int player;
	public:
		Watch(RenderObjClass *root, Drawable *draw, SceneClass *scene, CameraClass &cam, int observer)
			: prior(current), target(root), world(scene), id(INVALID_DRAWABLE_ID), player(observer)
		{
			if (!active) return;
			current = nullptr;
			if (!prior && &active->camera == &cam && draw && root->Peek_Scene() == scene &&
				root->Is_Really_Visible() && !ShaderClass::Is_Backface_Culling_Inverted() &&
				typeid(*root) == typeid(HLodClass))
			{
				id = draw->getID();
				current = this;
			}
		}
		~Watch() { if (prior || current) current = prior; }
		void evaluated(HLodClass &root, RenderInfoClass &info) override
		{
			if (&root != target || !active || &info.Camera != &active->camera) return;
			current = nullptr;
			Drawable *draw = TheGameClient ? TheGameClient->findDrawableByID(id) : nullptr;
			if (draw && root.Peek_Scene() == world && root.Is_Really_Visible() &&
				root.Get_User_Data() == draw->getDrawableInfo())
				active->visit(&root, *draw, player);
		}
	};

	void visit(RenderObjClass *root, Drawable &draw, int player)
	{
		Object *obj = draw.getObject();
		if (!live || !obj || !obj->isKindOf(KINDOF_VEHICLE) || !obj->isLocallyControlled()) return;
		Display *stats = probe ? &probe->current : nullptr;
		if (stats) ++stats->visible;
		const auto reject = [stats](Reject why) { if (stats) stats->reject(why); };
		auto *t = live->find(static_cast<unsigned>(obj->getID()));
		if (!t || t->observed != live->visit || t->visible == live->visit ||
			t->drawable != static_cast<unsigned>(draw.getID()) || live->observer != player ||
			!t->position.same(Position(*obj->getPosition())) || !Eligible(*obj, draw)) return reject(Reject::Track);
		if (stats)
		{
			++stats->tracked;
			if (t->segment) ++stats->matched;
		}
		if (typeid(*root) != typeid(HLodClass) || root->Is_Force_Visible() || root->Get_Container() ||
			root->Get_User_Data() != draw.getDrawableInfo() ||
			(TheInGameUI && TheInGameUI->getMousedOverDrawableID() == draw.getID())) return reject(Reject::Owner);
		const auto shadow = draw.getTemplate()->getShadowType();
		// Projected shadows and decals can flush before deferred stencil
		// units. Volume shadows consume the translated leaves afterwards.
		if (shadow != SHADOW_NONE && shadow != SHADOW_VOLUME) return reject(Reject::Shadow);
		auto **modules = draw.getDrawModulesNonDirty();
		if (!modules || !modules[0] || modules[1]) return reject(Reject::Module);
		auto *model = dynamic_cast<W3DModelDraw *>(modules[0]);
		if (!model || !model->hasIndependentMotionRoot(root)) return reject(Reject::Module);
		if (stats) ++stats->independent;
		auto *rig = static_cast<HLodClass *>(root);
		bool animated, sorted;
		const auto reason = rig->Check_Motion_Pose(animated, sorted);
		if (stats)
		{
			stats->animated += animated;
			stats->sorted += sorted;
		}
		if (reason != Reject::Count) return reject(reason);
		if (stats) ++stats->rigid;
		const Matrix3D original = root->Get_Transform();
		const Vector3 v = original.Get_Translation();
		// Vertical suspension is a client offset. Preserve it, but reject
		// stale roots or lateral offsets from other presentation effects.
		if (v.X != t->position.x || v.Y != t->position.y ||
			!(v.Z >= t->position.z - 4 && v.Z <= t->position.z + 4)) return reject(Reject::Origin);
		SphereClass sphere = root->Get_Bounding_Sphere();
		if (!interior(sphere)) return reject(Reject::Frustum);
		if (stats) ++stats->interior;
		Point offset;
		if (admitted == 64) return reject(Reject::Capacity);
		if (!t->admit(live->visit, live->phase, offset))
			return reject(t->frame == t->entered ? Reject::Entry :
				(!t->segment ? Reject::Segment : Reject::Distance));
		const Vector3 delta(offset.x, offset.y, offset.z);
		sphere.Center += delta;
		if (!interior(sphere) || !rig->Motion_Leaves_Inside(camera, delta))
		{
			t->visible = 0;
			return reject(Reject::Clip);
		}
		++admitted;
		if (live->apply)
		{
			if (saved.empty()) saved.reserve(64);
			saved.emplace_back();
			auto &entry = saved.back();
			root->Add_Ref();
			entry.root = rig;
			rig->Place_Motion_Pose(entry.pose, delta);
			if (stats)
			{
				++stats->placed;
				stats->visiblePlaced += entry.pose.visible;
				stats->visibleMoved += entry.pose.moved;
			}
		}
		if (!stats) return;
		++stats->admitted;
		if (!probe->prefer(t->object, t->drawable)) return;
		const auto p = root->Get_Position();
		auto &s = stats->sample;
		s.object = t->object;
		s.drawable = t->drawable;
		s.authority = t->position;
		s.original = {v.X, v.Y, v.Z};
		s.displayed = {p.X, p.Y, p.Z};
		if (!project(s.original, s.originalX, s.originalY) ||
			!project(s.displayed, s.screenX, s.screenY)) probe->failed = true;
	}
};

} }
