/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

namespace rts
{
namespace render
{
// A mesh only needs the inputs consumed by SetGameLightEnvironment.
// Keep the directional inputs together. A point still uses its original
// direction even though the adapter replaces its diffuse and attenuation.
class MeshLightEnvironment
{
	struct Triple
	{
		float X, Y, Z;
		template<class Vector>
		void set(const Vector &v) { X = v.X; Y = v.Y; Z = v.Z; }
	};
	struct Directional
	{
		Triple direction, diffuse;
	};
	struct Point
	{
		Triple center, ambient, diffuse;
		float inner, outer;
	};

public:
	enum { Capacity = 4 };

	// Tasks resolve the latest assignment at draw time, including null.
	// Leave invalid counts for the usual owner and failure gates without
	// inspecting any light slots.
	template<class Environment>
	const MeshLightEnvironment *Capture(const Environment *source)
	{
		if (!source)
			return nullptr;
		count = source->Get_Light_Count();
		if (count < 0 || count > Capacity)
			return this;

		ambient.set(source->Get_Equivalent_Ambient());
		pointMask = 0;
		for (int i = 0; i < count; ++i)
		{
			lights[i].direction.set(source->Get_Light_Direction(i));
			lights[i].diffuse.set(source->Get_Light_Diffuse(i));
			if (!source->isPointLight(i))
				continue;
			pointMask |= 1u << i;
			points[i].center.set(source->getPointCenter(i));
			points[i].ambient.set(source->getPointAmbient(i));
			points[i].diffuse.set(source->getPointDiffuse(i));
			points[i].inner = source->getPointIrad(i);
			points[i].outer = source->getPointOrad(i);
		}
		return this;
	}

	int Get_Light_Count() const { return count; }
	const Triple &Get_Equivalent_Ambient() const { return ambient; }
	const Triple &Get_Light_Direction(int i) const { return lights[i].direction; }
	const Triple &Get_Light_Diffuse(int i) const { return lights[i].diffuse; }
	bool isPointLight(int i) const { return (pointMask & (1u << i)) != 0; }
	const Triple &getPointCenter(int i) const { return points[i].center; }
	const Triple &getPointAmbient(int i) const { return points[i].ambient; }
	const Triple &getPointDiffuse(int i) const { return points[i].diffuse; }
	float getPointIrad(int i) const { return points[i].inner; }
	float getPointOrad(int i) const { return points[i].outer; }

private:
	friend class MeshLaneLights;
	friend class RigidWalk;
	int count;
	unsigned int pointMask;
	Triple ambient;
	Directional lights[Capacity];
	Point points[Capacity];
};

void SetGameLightEnvironment(const MeshLightEnvironment *lightEnvironment);
}
}
