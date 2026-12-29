/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_WIN64)
#include "ValidationProfileRoot.h"
#include <atomic>
#include <stdio.h>

namespace rts { namespace benchmark_audio {

// Only WinMain arms this before constructing any services. Retain selection
// across device reopens. The shared audio library also serves other titles.
struct Session
{
	bool enabled = false;
	std::atomic<unsigned> opened{0}, closed{0}, started{0}, submitted{0};
	std::atomic<bool> failed{false}, measuring{false};
	std::atomic<unsigned> played{0};

	// Only count buffers which reach the actual engine callback while the
	// scenario is being measured. A successful submit may still be flushed.
	void bufferStarted() noexcept
	{
		if (measuring.load(std::memory_order_acquire))
			played.fetch_add(1, std::memory_order_relaxed);
	}

	void measure(bool active) noexcept
	{
		if (!enabled) return;
		if (measuring.exchange(active) == active) failed.store(true);
	}

	template<class Master>
	bool mute(Master &voice) noexcept
	{
		// Do this before creating any sources. Never change the endpoint
		// or a source volume, since both affect other measurements.
		float gain = 1.0f;
		if (voice.SetVolume(0.0f, 0) == S_OK) voice.GetVolume(&gain);
		if (gain != 0.0f) {
			failed.store(true, std::memory_order_relaxed);
			return false;
		}
		opened.fetch_add(1, std::memory_order_relaxed);
		return true;
	}

	template<class Master>
	void finish(Master &voice) noexcept
	{
		float gain = 1.0f;
		voice.GetVolume(&gain);
		if (gain != 0.0f) failed.store(true, std::memory_order_relaxed);
		closed.fetch_add(1, std::memory_order_relaxed);
	}

	// Read the totals after all services and callbacks have joined.
	bool valid() const
	{
		return enabled && !failed.load() && opened.load() && opened.load() == closed.load() &&
			started.load() && submitted.load() && played.load() && !measuring.load();
	}

	bool publish() const
	{
		char root[MAX_PATH], path[MAX_PATH];
		if (validation::ReadProcessLocalProfileRoot(root, sizeof(root)) !=
			validation::PROCESS_LOCAL_PROFILE_ROOT_VALID ||
			_snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\OffscreenAudio-%lu.csv",
				root, GetCurrentProcessId()) < 0) return false;
		FILE *out = fopen(path, "wx");
		if (!out) return false;
		const bool ok = fprintf(out, "pid,muted_masters,closed_masters,starts,buffers,measured_playbacks,failed\n"
			"%lu,%u,%u,%u,%u,%u,%d\n", GetCurrentProcessId(), opened.load(), closed.load(),
			started.load(), submitted.load(), played.load(), failed.load() ? 1 : 0) > 0;
		return fclose(out) == 0 && ok && valid();
	}
};

inline Session &Mix()
{
	static Session session;
	return session;
}

} }
#endif
