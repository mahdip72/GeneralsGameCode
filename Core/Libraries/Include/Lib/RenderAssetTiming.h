#pragma once

// Opt-in timings during W3DView::update and terrain invalidation events on the game thread.
// Set RTS_RENDER_ASSET_TIMING_DIR to an existing directory before launch.
#if defined(_WIN64)
#include <windows.h>
#include <share.h>
#include <stdio.h>

namespace rts { namespace render_asset_timing {

class Capture
{
public:
	Capture() : m_file(NULL), m_frequency(0), m_rows(0)
	{
		char directory[MAX_PATH];
		const DWORD length = GetEnvironmentVariableA("RTS_RENDER_ASSET_TIMING_DIR", directory, sizeof(directory));
		if (length == 0 || length >= sizeof(directory))
			return;

		const DWORD attributes = GetFileAttributesA(directory);
		LARGE_INTEGER frequency;
		if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY) ||
			!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0)
			return;

		char path[MAX_PATH + 80];
		_snprintf(path, sizeof(path), "%s\\render-asset-timing-%lu-%lu.csv",
			directory, GetCurrentProcessId(), GetTickCount());
		path[sizeof(path) - 1] = '\0';
		m_file = _fsopen(path, "w+x", _SH_DENYWR);
		if (!m_file)
			return;

		m_frequency = frequency.QuadPart;
		setvbuf(m_file, NULL, _IOFBF, 16384);
		fputs("qpc_frequency,logic_frame,phase,asset,begin_qpc,end_qpc\n", m_file);
	}

	~Capture()
	{
		if (m_file)
			fclose(m_file);
	}

	bool canRecord() const { return m_file != NULL && m_rows < MaxEvents; }

	void record(unsigned int frame, const char *phase, const char *asset, __int64 begin, __int64 end)
	{
		// Retain scopes of at least 0.25 ms without sampling away rare first uses.
		if (end <= begin || end - begin < (m_frequency + 3999) / 4000 || !canRecord())
			return;

		writeRow(frame, phase, asset, begin, end);
	}

	void markEvent(unsigned int frame, const char *phase)
	{
		LARGE_INTEGER now;
		if (canRecord() && QueryPerformanceCounter(&now))
			writeRow(frame, phase, NULL, now.QuadPart, now.QuadPart);
	}

private:
	void writeRow(unsigned int frame, const char *phase, const char *asset, __int64 begin, __int64 end)
	{
		fprintf(m_file, "%I64d,%u,%s,\"", m_frequency, frame, phase);
		if (asset)
		{
			for (const char *c = asset; *c; ++c)
			{
				if (*c == '"')
					fputc('"', m_file);
				fputc(*c == '\r' || *c == '\n' ? ' ' : *c, m_file);
			}
		}
		fprintf(m_file, "\",%I64d,%I64d\n", begin, end);

		if (++m_rows == MaxEvents)
			fprintf(m_file, "%I64d,%u,capture-limit,\"\",%I64d,%I64d\n", m_frequency, frame, end, end);
	}

	enum { MaxEvents = 16384 };
	FILE *m_file;
	__int64 m_frequency;
	unsigned int m_rows;

	Capture(const Capture &);
	Capture &operator=(const Capture &);
};

class ViewFrame;

inline Capture *&gameThreadCapture()
{
	static thread_local Capture *capture = NULL;
	return capture;
}

inline void markEvent(unsigned int frame, const char *phase)
{
	if (Capture *capture = gameThreadCapture())
		capture->markEvent(frame, phase);
}

inline ViewFrame *&activeViewFrame()
{
	static thread_local ViewFrame *frame = NULL;
	return frame;
}

class ViewFrame
{
public:
	explicit ViewFrame(unsigned int frame)
		: m_capture(viewCapture()), m_previous(NULL), m_frame(frame), m_active(m_capture.canRecord())
	{
		if (m_active)
		{
			gameThreadCapture() = &m_capture;
			m_previous = activeViewFrame();
			activeViewFrame() = this;
		}
	}

	~ViewFrame()
	{
		if (m_active)
			activeViewFrame() = m_previous;
	}

private:
	friend class Scope;
	Capture &m_capture;
	ViewFrame *m_previous;
	unsigned int m_frame;
	bool m_active;

	static Capture &viewCapture()
	{
		// The game thread owns the client view and the capture stream.
		static Capture capture;
		return capture;
	}

	ViewFrame(const ViewFrame &);
	ViewFrame &operator=(const ViewFrame &);
};

class Scope
{
public:
	explicit Scope(const char *phase, const char *asset = NULL)
		: m_view(activeViewFrame()), m_phase(phase), m_asset(asset), m_begin(0)
	{
		LARGE_INTEGER now;
		if (m_view && m_view->m_capture.canRecord() && QueryPerformanceCounter(&now))
			m_begin = now.QuadPart;
	}

	~Scope()
	{
		LARGE_INTEGER now;
		if (m_begin && QueryPerformanceCounter(&now))
			m_view->m_capture.record(m_view->m_frame, m_phase, m_asset, m_begin, now.QuadPart);
	}

private:
	ViewFrame *m_view;
	const char *m_phase;
	const char *m_asset;
	__int64 m_begin;

	Scope(const Scope &);
	Scope &operator=(const Scope &);
};

} }

#else

namespace rts { namespace render_asset_timing {

inline void markEvent(unsigned int, const char *) {}

class ViewFrame
{
public:
	explicit ViewFrame(unsigned int) {}
};

class Scope
{
public:
	explicit Scope(const char *, const char * = 0) {}
};

} }

#endif
