/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/

#ifndef RTS_RENDERER_GAME_DIRECTIONAL_LIGHTS_H
#define RTS_RENDERER_GAME_DIRECTIONAL_LIGHTS_H

#include "Renderer/LegacyColorPacking.h"
#include "Renderer/LegacyRenderState.h"
#include "Renderer/MeshLightEnvironment.h"
#include "Renderer/RendererDevice.h"
#include <type_traits>
#if defined(_M_X64) || defined(__x86_64__)
#include <xmmintrin.h>
#endif

namespace rts
{
namespace render
{
// Reuse invariant slot fields across mesh publications. Direction and
// diffuse always come from the current mesh, including the sign of zero.
// No environment, owner or publication is cached.
class GameDirectionalLights
{
public:
	RenderFloat4 QuantizeAmbient(float x, float y, float z)
	{
#if defined(_M_X64) || defined(__x86_64__)
		// Packing clamps either sign of zero to zero. NaNs always miss.
		// The decode divisions also depend on the active FP controls.
		const unsigned controls = _mm_getcsr() & ~0x3fu;
		if (controls == ambientControls && x == red && y == green && z == blue)
			return decoded;
		red = x;
		green = y;
		blue = z;
		ambientControls = controls;
		decoded = DecodeLegacyAmbientColor(PackLegacyARGB(x, y, z, 0.0f));
		return decoded;
#else
		return DecodeLegacyAmbientColor(PackLegacyARGB(x, y, z, 0.0f));
#endif
	}

	template<typename Environment, typename Owner>
	bool TryPublish(const Environment &environment, int count,
		const RenderFloat4 &ambient, Owner &owner, RenderResult &result)
	{
		if (publishing || static_cast<unsigned int>(count) > LEGACY_LIGHT_COUNT)
			return false;
		// The title adapter retains its ordinary mixed-light conversion.
		// Mesh inputs already own the active point fields and mask.
		constexpr bool mesh = std::is_same<Environment, MeshLightEnvironment>::value;
		if constexpr (!mesh)
			for (int i = 0; i < count; ++i)
				if (environment.isPointLight(i))
					return false;

		// Restore the exact disabled defaults when a shorter list arrives.
		while (active > count)
			lights[--active] = LegacyLightState();
		while (active < count)
		{
			LegacyLightState &light = lights[active];
			light.enabled = true;
			if (active == 0)
				light.specular.x = light.specular.y = light.specular.z = 1.0f;
			++active;
		}
		for (int i = 0; i < count; ++i)
		{
			LegacyLightState &light = lights[i];
			const auto &direction = environment.Get_Light_Direction(i);
			light.direction.x = -direction.X;
			light.direction.y = -direction.Y;
			light.direction.z = -direction.Z;
			if constexpr (mesh)
			{
				if (environment.isPointLight(i))
				{
					const auto &d = environment.getPointDiffuse(i);
					const auto &a = environment.getPointAmbient(i);
					const auto &p = environment.getPointCenter(i);
					light.type = RENDER_LIGHT_POINT;
					light.diffuse.x = d.X; light.diffuse.y = d.Y; light.diffuse.z = d.Z;
					light.ambient.x = a.X; light.ambient.y = a.Y; light.ambient.z = a.Z;
					light.position.x = p.X; light.position.y = p.Y; light.position.z = p.Z;
					const float inner = environment.getPointIrad(i);
					const float outer = environment.getPointOrad(i);
					light.range = outer;
					light.attenuation1 = ::fabs(static_cast<double>(inner) -
						static_cast<double>(outer)) < 1e-5 ? 0.0f : 0.1f / inner;
					light.attenuation2 = 8.0f / (outer * outer);
					continue;
				}
			}
			if (light.type == RENDER_LIGHT_POINT)
			{
				// A directional slot can follow a point in either adapter.
				light.type = RENDER_LIGHT_DIRECTIONAL;
				light.ambient.x = light.ambient.y = light.ambient.z = 0.0f;
				light.position.x = light.position.y = light.position.z = 0.0f;
				light.range = light.attenuation1 = light.attenuation2 = 0.0f;
			}
			const auto &diffuse = environment.Get_Light_Diffuse(i);
			light.diffuse.x = diffuse.X;
			light.diffuse.y = diffuse.Y;
			light.diffuse.z = diffuse.Z;
		}

		// A completion may reenter the adapter. The nested call builds a
		// private ordinary snapshot, leaving these synchronous inputs intact.
		struct Publication
		{
			explicit Publication(bool &flag) : busy(flag) { busy = true; }
			~Publication() { busy = false; }
			bool &busy;
		} publication(publishing);
		result = owner.SetGameLightEnvironmentSnapshot(ambient, lights);
		return true;
	}

private:
#if defined(_M_X64) || defined(__x86_64__)
	unsigned ambientControls = ~0u;
	float red = 0, green = 0, blue = 0;
	RenderFloat4 decoded;
#endif
	bool publishing = false;
	int active = 0;
	LegacyLightState lights[LEGACY_LIGHT_COUNT];
};
}
}

#endif
