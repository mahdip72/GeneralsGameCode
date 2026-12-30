#include "Lib/RigidMetricsCsv.h"

#include <fstream>
#include <iterator>
#include <string>

namespace
{
using rts::rigid_csv::File;
using rts::rigid_csv::Session;
int failures = 0;

void check(bool ok, const char *message)
{
	if (!ok)
	{
		fprintf(stderr, "FAIL: %s\n", message);
		++failures;
	}
}

bool absent(const std::string &path)
{
	return GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES &&
		GetLastError() == ERROR_FILE_NOT_FOUND;
}

std::string read(const std::string &path)
{
	std::ifstream file(path, std::ios::binary);
	check(file.is_open(), "read exported CSV");
	return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

void table(const std::string &path, const char *label)
{
	if (File trace{path.c_str()})
	{
		trace.print("reason,groups,singletons,draws\n");
		for (int i = 0; i < 37; ++i)
			trace.print("%s,%llu,%llu,%llu\n", label, ~0ULL, ~0ULL, ~0ULL);
	}
}
}

int main()
{
	// Use only a newly created private test directory, never an inherited
	// telemetry directory or a different run's existing files.
	const std::string root = "rigid-csv-" + std::to_string(GetCurrentProcessId());
	if (!CreateDirectoryA(root.c_str(), nullptr)) return 1;
	const std::string path = root + "\\sample.csv", expected = root + "\\direct.csv";
	const std::string label = "lighting_range_or_attenuation";
	table(expected, label.c_str());
	const std::string reference = read(expected);
	check(reference.find("reason,groups,singletons,draws\r\n" + label +
		",18446744073709551615,18446744073709551615,18446744073709551615\r\n") == 0,
		"direct fallback preserves text mode and unsigned widths");
	{
		Session session;
		std::string name = path, value = label;
		table(name, value.c_str());
		name.back() = value[0] = 'X';
		check(absent(path) && absent(name), "no physical writes while sampling");
		check(session.finish() && session.finish(), "publication is idempotent");
		check(read(path) == reference, "snapshot owns its filename and full text");
	}
	check(DeleteFileA(path.c_str()) != FALSE, "remove first export");

	{
		Session session;
		table(expected, "collision");
		table(path, label.c_str());
		table(path, "duplicate");
		check(!session.finish(), "exclusive-create collisions are reported");
		check(read(expected) == reference && read(path) == reference,
			"pre-existing and first queued writer win, later files still publish");
	}
	check(DeleteFileA(path.c_str()) != FALSE, "remove first writer");
	{
		Session session;
		table(path, std::string(4096, 'x').c_str());
		check(!session.finish() && absent(path), "overflow cannot publish a partial table");
	}
	{
		Session session;
		for (int i = 0; i < 26; ++i)
			table(root + "\\" + std::to_string(i), label.c_str());
		check(absent(root + "\\0"), "both complete sets fit without early writes");
	}
	for (int i = 0; i < 26; ++i)
	{
		const std::string file = root + "\\" + std::to_string(i);
		check(read(file) == reference, "scope exit publishes every snapshot");
		check(DeleteFileA(file.c_str()) != FALSE, "remove exported snapshot");
	}
	{
		Session fresh;
		check(fresh.finish() && absent(path), "later sessions do not republish stale entries");
	}
	check(DeleteFileA(expected.c_str()) != FALSE, "remove reference");
	check(RemoveDirectoryA(root.c_str()) != FALSE, "remove private directory");
	return failures ? 1 : 0;
}
