/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
#include "Renderer/GameDirectionalLights.h"
#include <cmath>
#include <cstddef>
#include <cstring>
#include <type_traits>

namespace rts { namespace render {

// One producer-local witness. A clean shadow still needs a matching
// no-write publication. While dirty, an unchanged live lighting revision
// suffices even if unrelated state has been edited between commands.
// No mesh, environment, device or borrowed state pointer survives the call.
class MeshLaneLights
{
	static_assert(std::is_standard_layout<MeshLightEnvironment>::value &&
		sizeof(MeshLightEnvironment::Directional) == 6 * sizeof(float) &&
		offsetof(MeshLightEnvironment, lights) == sizeof(int) + sizeof(unsigned) + 3 * sizeof(float) &&
		offsetof(MeshLightEnvironment, points) == offsetof(MeshLightEnvironment, lights) +
			MeshLightEnvironment::Capacity * sizeof(MeshLightEnvironment::Directional),
		"The active directional prefix must contain only initialized fields");
public:
	enum Result { Declined, Published, Reused };
	MeshLaneLights() = default;
	MeshLaneLights(const MeshLaneLights &) = delete;
	MeshLaneLights &operator=(const MeshLaneLights &) = delete;

	// The caller has admitted this light command. No callback or completion
	// service is allowed until its publication is complete.
	Result Publish(const MeshLightEnvironment &source, MeshWorldStream *chain = nullptr)
	{
		const int count = source.count;
		if (static_cast<unsigned>(count) > MeshLightEnvironment::Capacity) return Declined;
		const unsigned controls = _mm_getcsr() & ~_MM_EXCEPT_MASK;
		if ((controls & _MM_MASK_MASK) != _MM_MASK_MASK) return Declined;
		// The active directional prefix includes count, mask, ambient and
		// only the initialized slots. Point attenuation always runs afresh.
		const size_t size = offsetof(MeshLightEnvironment, lights) +
			static_cast<size_t>(count) * sizeof(source.lights[0]);
		if (!source.pointMask && Proof.revision && controls == Controls && Size == size &&
			!std::memcmp(Key, &source, size) &&
			LegacyShadowSnapshot::RepeatMeshLighting(Proof, AllowDirty, chain)) return Reused;

		const auto &rgb = source.Get_Equivalent_Ambient();
		const RenderFloat4 ambient = Converter.QuantizeAmbient(rgb.X, rgb.Y, rgb.Z);
		Publisher publisher;
		RenderResult result;
		if (!Converter.TryPublish(source, count, ambient, publisher, result) ||
			result != RENDER_RESULT_OK) return Declined;
		// Match QuantizeAmbient's NaN miss policy as well as its FP controls.
		Proof = {};
		if (!source.pointMask && !std::isnan(rgb.X) && !std::isnan(rgb.Y) && !std::isnan(rgb.Z))
			Proof = LegacyShadowSnapshot::PublishedMeshLighting();
		if (Proof.revision) {
			std::memcpy(Key, &source, size);
			Controls = controls;
			Size = size;
			// Repeating a directional list only copies or flips signs. The
			// ambient cache also compares floats, which can set MXCSR's
			// denormal flag. Keep that comparison on dirty subnormal inputs.
			AllowDirty = !Subnormal(rgb.X) && !Subnormal(rgb.Y) && !Subnormal(rgb.Z);
		}
		return Published;
	}

private:
	static bool Subnormal(float value)
	{
		unsigned bits;
		std::memcpy(&bits, &value, sizeof(bits));
		bits &= 0x7fffffffU;
		return bits && bits < 0x00800000U;
	}

	struct Publisher
	{
		RenderResult SetGameLightEnvironmentSnapshot(const RenderFloat4 &ambient,
			const LegacyLightState (&lights)[LEGACY_LIGHT_COUNT])
		{
			// QuantizeAmbient decodes four packed bytes, so each component
			// satisfies the ordinary finite-color gate.
			TrackValidatedLegacyLightEnvironment(ambient, lights);
			return RENDER_RESULT_OK;
		}
	};
	GameDirectionalLights Converter;
	LegacyShadowSnapshot::MeshLighting Proof{};
	unsigned Controls = 0;
	bool AllowDirty = false;
	size_t Size = 0;
	unsigned char Key[offsetof(MeshLightEnvironment, points)];
};

} }
#endif
