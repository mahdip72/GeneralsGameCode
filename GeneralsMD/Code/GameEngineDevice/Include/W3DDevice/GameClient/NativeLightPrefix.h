/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_WIN64) && RTS_ZEROHOUR && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC) && \
	(defined(_CPPRTTI) || defined(__cpp_rtti))
#define RTS_ZH_LIGHT_PREFIX

#include "WW3D2/light.h"
#include "WW3D2/lightenvironment.h"
#include <cstring>
#include <typeinfo>
#include <xmmintrin.h>

namespace rts { namespace render {

// A local environment with the same storage as LightEnvironmentClass. Only
// the directional fields initialized by Add_Light can enter the prefix.
class SceneLightEnvironment : public LightEnvironmentClass
{
	struct Values { Vector3 direction, ambient, diffuse; };
	static_assert(sizeof(Values) == 9 * sizeof(float), "Light keys must have no padding");

public:
	struct Prefix
	{
		int count = 0;
		unsigned mxcsr;
		Vector3 sceneAmbient;
		Values source[MAX_LIGHTS];
		Vector3 outputAmbient;
		int accepted;
		Values sorted[MAX_LIGHTS];
	};

	enum class Result { Declined, Evaluated, Hit };

	// Call immediately after Reset, before adding any local lights. Decline
	// without touching the environment so callbacks still see the live loop.
	Result addPrefix(Prefix &prefix, LightClass *const *lights, int count)
	{
		unsigned fill;
		std::memcpy(&fill, &FillIntensity, sizeof(fill));
		const unsigned csr = _mm_getcsr();
		if (fill || LightCount || !lights || count <= 0 || count > MAX_LIGHTS ||
			(csr & _MM_MASK_MASK) != _MM_MASK_MASK) return Result::Declined;

		// With zero fill, directional lights ignore intensity, attenuation
		// and the object center. Compare even rejected lights in source order.
		Values source[MAX_LIGHTS];
		for (int i = 0; i < count; ++i) {
			LightClass *light = lights[i];
			if (!light || typeid(*light) != typeid(LightClass) || light->Get_Container() ||
				light->Get_Render_Hook() || light->Get_Type() != LightClass::DIRECTIONAL)
				return Result::Declined;
			// Exact unparented LightClass has a no-op Validate_Transform.
			source[i].direction = light->Get_Transform_No_Validity_Check().Get_Z_Vector();
			light->Get_Ambient(&source[i].ambient);
			light->Get_Diffuse(&source[i].diffuse);
		}

		if (prefix.count == count && prefix.mxcsr == csr &&
			!std::memcmp(&prefix.sceneAmbient, &OutputAmbient, sizeof(Vector3)) &&
			!std::memcmp(prefix.source, source, count * sizeof(Values))) {
			OutputAmbient = prefix.outputAmbient;
			LightCount = prefix.accepted;
			for (int i = 0; i < LightCount; ++i) {
				InputLightStruct &light = InputLights[i];
				light.Direction = prefix.sorted[i].direction;
				light.Ambient = prefix.sorted[i].ambient;
				light.Diffuse = prefix.sorted[i].diffuse;
				light.DiffuseRejected = light.m_point = false;
			}
			// Keep Reset's current ObjectCenter for following point/spot lights.
			return Result::Hit;
		}

		// Keep thresholding, ambient accumulation and stable ties in the
		// original implementation. Never skip a change to sticky FP flags.
		const Vector3 ambient = OutputAmbient;
		for (int i = 0; i < count; ++i) Add_Light(*lights[i]);
		if (_mm_getcsr() == csr) {
			prefix.count = count;
			prefix.mxcsr = csr;
			prefix.sceneAmbient = ambient;
			for (int i = 0; i < count; ++i) prefix.source[i] = source[i];
			prefix.outputAmbient = OutputAmbient;
			prefix.accepted = LightCount;
			for (int i = 0; i < LightCount; ++i) {
				const InputLightStruct &light = InputLights[i];
				prefix.sorted[i] = {light.Direction, light.Ambient, light.Diffuse};
			}
		}
		return Result::Evaluated;
	}
};

} }
#endif
