#pragma once

#include "../../Include/Renderer/OffscreenBenchmark.h"
#include "../../Include/Renderer/BenchmarkFrameIntegrity.h"
#include <dxgi.h>
#include <stdint.h>
#include <stdio.h>

namespace rts { namespace render { namespace detail {

// The copy has already been submitted by the owner. Retry only a busy
// staging resource and never turn device removal into a timeout.
template<class Map, class Clock, class Yield>
HRESULT MapOffscreenReadback(Map map, Clock clock, Yield yield, ULONGLONG timeoutMs)
{
	const ULONGLONG start = clock();
	do
	{
		const HRESULT result = map();
		if (result != DXGI_ERROR_WAS_STILL_DRAWING)
			return result;
		yield();
	} while (clock() - start < timeoutMs);
	return HRESULT_FROM_WIN32(WAIT_TIMEOUT);
}

class OffscreenBenchmarkCapture
{
public:
	OffscreenBenchmarkCapture() : m_frameOrdinal(0), m_byLogicFrame(false) { m_directory[0] = 0; }

	bool configure()
	{
		m_frameOrdinal = 0;
		wchar_t ordinal[21];
		const DWORD count = GetEnvironmentVariableW(L"GGC_BENCHMARK_OFFSCREEN_CAPTURE_FRAME", ordinal, _countof(ordinal));
		if (count == 0 || count >= _countof(ordinal))
			return false;
		uint64_t frame = 0;
		for (DWORD index = 0; index < count; ++index)
		{
			if (ordinal[index] < L'0' || ordinal[index] > L'9')
				return false;
			const unsigned int digit = static_cast<unsigned int>(ordinal[index] - L'0');
			if (frame > (UINT64_MAX - digit) / 10)
				return false;
			frame = 10 * frame + digit;
		}
		if (frame == 0)
			return false;

		wchar_t directory[MAX_PATH];
		const DWORD length = GetEnvironmentVariableW(L"RTS_PRESENT_FRAME_TIMING_DIR", directory, MAX_PATH);
		if (length < 3 || length >= MAX_PATH)
			return false;
		const bool driveAbsolute = directory[1] == L':' && (directory[2] == L'\\' || directory[2] == L'/');
		const bool uncAbsolute = directory[0] == L'\\' && directory[1] == L'\\';
		if (!driveAbsolute && !uncAbsolute)
			return false;
		const DWORD absoluteLength = GetFullPathNameW(directory, MAX_PATH, m_directory, 0);
		if (absoluteLength == 0 || absoluteLength >= MAX_PATH - 80)
			return false;
		const DWORD attributes = GetFileAttributesW(m_directory);
		if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY))
			return false;

		m_byLogicFrame = IsOffscreenBenchmarkFlagSet(L"GGC_BENCHMARK_OFFSCREEN_CAPTURE_LOGIC");
		if (m_byLogicFrame)
		{
#if defined(_WIN64)
			if (frame > UINT32_MAX)
				return false;
			BenchmarkCapture().target.store(frame, std::memory_order_release);
#else
			return false;
#endif
		}
		m_frameOrdinal = frame;
		return true;
	}

	uint64_t frameOrdinal() const { return m_frameOrdinal; }

	bool matches(uint64_t ordinal) const
	{
#if defined(_WIN64)
		if (m_byLogicFrame)
			return BenchmarkCapture().matches(ordinal);
#endif
		return ordinal && ordinal == m_frameOrdinal;
	}

	bool write(const void *pixels, unsigned int width, unsigned int height) const
	{
		if (m_frameOrdinal == 0 || pixels == 0 || width != OffscreenBenchmarkWidth || height != OffscreenBenchmarkHeight)
			return false;
		wchar_t path[MAX_PATH], pending[MAX_PATH];
		if (_snwprintf_s(path, _countof(path), _TRUNCATE, L"%ls\\offscreen-frame-%lu-%llu.bmp", m_directory,
			GetCurrentProcessId(), static_cast<unsigned long long>(m_frameOrdinal)) < 0 ||
			_snwprintf_s(pending, _countof(pending), _TRUNCATE, L"%ls.pending", path) < 0)
			return false;

		BITMAPINFOHEADER image = {};
		image.biSize = sizeof(image);
		image.biWidth = width;
		image.biHeight = -static_cast<LONG>(height);
		image.biPlanes = 1;
		image.biBitCount = 32;
		image.biCompression = BI_RGB;
		image.biSizeImage = width * height * 4;

		BITMAPFILEHEADER header = {};
		header.bfType = 0x4D42;
		header.bfOffBits = sizeof(header) + sizeof(image);
		header.bfSize = header.bfOffBits + image.biSizeImage;

		HANDLE file = CreateFileW(pending, GENERIC_WRITE, 0, 0, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, 0);
		if (file == INVALID_HANDLE_VALUE)
			return false;
		const bool wrote = writeAll(file, &header, sizeof(header)) && writeAll(file, &image, sizeof(image)) &&
			writeAll(file, pixels, image.biSizeImage);
		const bool closed = CloseHandle(file) != FALSE;
		if (!wrote || !closed || !MoveFileW(pending, path))
		{
			DeleteFileW(pending);
			return false;
		}
		fprintf(stderr, "GGC_OFFSCREEN_BENCHMARK_CAPTURE frame=%llu width=%u height=%u\n",
			static_cast<unsigned long long>(m_frameOrdinal), width, height);
		return true;
	}

private:
	static bool writeAll(HANDLE file, const void *data, DWORD bytes)
	{
		DWORD written = 0;
		return WriteFile(file, data, bytes, &written, 0) && written == bytes;
	}

	uint64_t m_frameOrdinal;
	bool m_byLogicFrame;
	wchar_t m_directory[MAX_PATH];
};

} } }
