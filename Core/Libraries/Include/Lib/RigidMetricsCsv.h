#pragma once

#if defined(_WIN64)
#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <memory>

namespace rts { namespace rigid_csv {

class File;

// The native resource owner samples rigid counters on the game thread. Only
// formatted bytes cross the end of the frame, never renderer state or FILEs.
class Session
{
	struct Record
	{
		char path[MAX_PATH];
		char text[4096]; // The largest table has 37 labels and three uint64 columns.
		size_t size;
	};
	enum { Capacity = 2 * 13 }; // warmup and stop, including optional typed state

	friend class File;
	static Session *&current()
	{
		static thread_local Session *selected = nullptr;
		return selected;
	}

	Session *previous;
	// Keep diagnostic storage independent of the game's global new[] pool.
	std::unique_ptr<Record[], decltype(&std::free)> records{nullptr, &std::free};
	unsigned count = 0;
	bool ok = true;

	void publish()
	{
		for (unsigned i = 0; i < count; ++i)
		{
			const Record &record = records[i];
			if (!record.size) { ok = false; continue; }
			// Preserve the original exclusive text-mode open and first-writer
			// ordering, including repeated counters that give the same filename.
			FILE *file = fopen(record.path, "wx");
			if (!file) { ok = false; continue; }
			if (fwrite(record.text, 1, record.size, file) != record.size) ok = false;
			if (fclose(file) != 0) ok = false;
		}
		count = 0;
	}

	Record *reserve(const char *path)
	{
		// This is reached only under the existing producer telemetry opt-in.
		if (!records) records.reset(static_cast<Record *>(std::malloc(sizeof(Record) * Capacity)));
		if (!records) return nullptr;
		if (count == Capacity) publish(); // Extra probes retain FIFO semantics.
		Record &record = records[count];
		// Freeze relative destinations before engine teardown can change CWD.
		const DWORD n = GetFullPathNameA(path, MAX_PATH, record.path, nullptr);
		if (!n || n >= MAX_PATH)
		{
			publish();
			return nullptr;
		}
		record.size = 0;
		++count;
		return &record;
	}

public:
	Session() : previous(current()) { current() = this; }
	Session(const Session &) = delete;
	Session &operator=(const Session &) = delete;
	~Session() { finish(); }

	bool finish()
	{
		if (current() == this)
		{
			current() = previous;
			publish();
			if (!ok) OutputDebugStringA("rigid metrics: incomplete CSV export.\n");
		}
		return ok;
	}
};

class File
{
	Session::Record *record;
	FILE *direct;

public:
	explicit File(const char *path) :
		record(Session::current() ? Session::current()->reserve(path) : nullptr),
		direct(record ? nullptr : fopen(path, "wx")) {}
	File(const File &) = delete;
	File &operator=(const File &) = delete;
	~File() { if (direct) fclose(direct); }
	explicit operator bool() const { return record || direct; }

	void print(const char *format, ...)
	{
		va_list args;
		va_start(args, format);
		if (record)
		{
			const size_t available = sizeof(record->text) - record->size;
			const int n = vsnprintf(record->text + record->size, available, format, args);
			if (n < 0 || static_cast<size_t>(n) >= available)
			{
				record->size = 0; // Never publish a partial table.
				record = nullptr;
			}
			else record->size += static_cast<size_t>(n);
		}
		else if (direct) vfprintf(direct, format, args);
		va_end(args);
	}
};

} }
#endif
