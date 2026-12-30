/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Renderer/RendererDevice.h"
#include "Lib/NativePerformanceWin.h"
#include <cstring>
#if defined(_M_X64) && !defined(_M_ARM64EC)
#include <xmmintrin.h>
#endif

namespace rts { namespace render { namespace detail {

inline bool RigidRangeReuseRequested()
{
#if defined(_M_X64) && !defined(_M_ARM64EC)
	char setting[2] = {};
	return performance::UseNativeDefaults() &&
		GetEnvironmentVariableA("RTS_RIGID_RANGE_REUSE", setting, sizeof(setting)) == 1 && setting[0] == '1';
#else
	return false;
#endif
}

// This is the existing packed geometry key. A certified entry also proves
// that the owner checked every declared interval and every referenced index
// of this exact R16 sequence before packing it. It says nothing about worlds,
// lights, pipeline eligibility, or the lifetime of the current bindings.
struct RigidRangeProof
{
	struct Binding
	{
		GpuHandle vb, ib;
		unsigned int vbVersion, ibVersion, stride, vbOffset, ibOffset;
	};
	void invalidate() { count = 0; }

	// The checked caller publishes only after a successful geometry upload.
	void publish(const Binding &current, const RenderRigidRange *draws, unsigned int size, bool checked)
	{
		static_assert(RENDER_RIGID_INSTANCE_MAX <= USHRT_MAX, "one bounded group per entry");
		if (!draws || size < 2 || size > RENDER_RIGID_INSTANCE_MAX)
		{
			invalidate();
			return;
		}
		binding = current;
		std::memcpy(ranges, draws, size * sizeof(*draws));
		certified = checked;
		count = static_cast<unsigned short>(size);
	}

	bool certifies(const Binding &current, const RenderRigidRange *draws, unsigned int size) const
	{
		// Geometry packed after a potentially trapping record build can
		// still serve the ordinary cache, never a future early lookup.
		return certified && matches(current, draws, size);
	}

	bool matches(const Binding &current, const RenderRigidRange *draws, unsigned int size) const
	{
		static_assert(sizeof(RenderRigidRange) == 6 * sizeof(unsigned int), "range key has no padding");
		return count && count == size && draws && binding.vb == current.vb && binding.ib == current.ib &&
			binding.vbVersion == current.vbVersion && binding.ibVersion == current.ibVersion &&
			binding.stride == current.stride && binding.vbOffset == current.vbOffset &&
			binding.ibOffset == current.ibOffset && !std::memcmp(ranges, draws, size * sizeof(*draws));
	}

	template<class Slot>
	static bool canReuse(const Slot &vb, const Slot &ib)
	{
#if defined(_M_X64) && !defined(_M_ARM64EC)
		// A successful early lookup spans only local record construction.
		// Keep the ordinary lookup after that work if FP traps can call out.
		return (_mm_getcsr() & _MM_MASK_MASK) == _MM_MASK_MASK && currentMirror(vb) && currentMirror(ib);
#else
		return false;
#endif
	}

private:
	Binding binding;
	// Keep the original four bytes for the group size and validation bit.
	unsigned short count = 0;
	bool certified = false;
	RenderRigidRange ranges[RENDER_RIGID_INSTANCE_MAX];

	template<class Slot>
	static bool currentMirror(const Slot &slot)
	{
		if (!slot.bufferContentValid || slot.bufferVersionWrapped) return false;
		if (slot.usage == RENDER_USAGE_IMMUTABLE)
			return slot.immutableBufferRecoverySource.size() == slot.byteCount;
		return slot.usage == RENDER_USAGE_DEFAULT && slot.bufferImage.size() == slot.byteCount;
	}
};

} } }
