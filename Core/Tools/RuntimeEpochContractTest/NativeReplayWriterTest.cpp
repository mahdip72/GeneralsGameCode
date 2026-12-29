#ifndef NOMINMAX
#define NOMINMAX
#endif
#define RTS_REPLAY_WRITER_TEST 1
#include "Lib/NativeReplayWriter.h"
#include "Lib/ReplayCommandContract.h"
#include "Lib/RuntimeEpochContract.h"

#include <array>
#include <latch>
#include <memory>
#include <thread>
#include <vector>

namespace
{
using namespace rts::replay_command;
using rts::replay::ReplayWriteQueue;
namespace epoch = rts::runtime_epoch;
int failures = 0;

void check(bool ok, const char *message)
{
	if (!ok) {
		std::fprintf(stderr, "FAIL: %s\n", message);
		++failures;
	}
}

enum class Fault { None, ShortWrite, Flush, StreamError };
struct Probe
{
	std::latch entered{1}, release{1};
	Fault fault = Fault::None;
	std::vector<Byte> bytes = std::vector<Byte>(512);
	std::size_t written = 0, calls = 0, flushes = 0;
	DWORD writer = 0;
};

struct Sink
{
	Probe *probe;
	std::size_t write(const void *data, std::size_t count) const noexcept
	{
		if (probe->calls++ == 0) {
			probe->writer = GetCurrentThreadId();
			probe->entered.count_down();
			probe->release.wait();
		}
		if (probe->fault == Fault::ShortWrite) --count;
		if (count > probe->bytes.size() - probe->written) return 0;
		std::memcpy(probe->bytes.data() + probe->written, data, count);
		probe->written += count;
		return count;
	}
	bool flush() const noexcept { ++probe->flushes; return probe->fault != Fault::Flush; }
	bool failed() const noexcept { return probe->fault == Fault::StreamError; }
};

void checkOrdering()
{
	Probe probe;
	ReplayWriteQueue<Sink, 8, 2> queue(Sink{&probe});
	check(!queue.start(2, 4), "reject a cursor before the payload");
	if (!queue.start(4, 4)) { check(false, "writer starts"); return; }
	Byte first[] = {0, 1, 2, 3, 4};
	check(queue.append(first, 5) && queue.append(first + 1, 2) && queue.flushTick(),
		"one tick concatenates independent command records");
	probe.entered.wait();
	first[0] = 99;
	const Byte second[] = {5, 6, 7, 8, 9};
	check(queue.append(second, 5) && queue.flushTick(), "next tick queues while disk is blocked");
	probe.release.count_down();
	check(queue.append(second, 5) && queue.append(second, 5) && queue.flushTick(),
		"oversized tick splits without splitting a command");
	for (unsigned i = 0; i != 200; ++i) {
		const auto value = static_cast<Byte>(i);
		check(queue.append(&value, 1) && queue.flushTick(), "bounded queue wraps under pressure");
	}
	check(queue.append(second, 5) && queue.finish() && queue.finish(), "stop drains an unflushed end record once");
	const Byte prefix[] = {0, 1, 2, 3, 4, 1, 2, 5, 6, 7, 8, 9, 5, 6, 7, 8, 9, 5, 6, 7, 8, 9};
	check(probe.writer != GetCurrentThreadId() && probe.written == 227 && queue.position() == 231,
		"consumer owns writes and the producer counts only admitted bytes");
	check(probe.calls == 205 && probe.flushes == 204, "flush exactly once per tick and at stop");
	check(std::memcmp(probe.bytes.data(), prefix, sizeof(prefix)) == 0 &&
		std::memcmp(probe.bytes.data() + 222, second, 5) == 0, "copied bytes survive buffer reuse");
	for (unsigned i = 0; i != 200; ++i) check(probe.bytes[22 + i] == i, "FIFO preserved");
	check(!queue.append(second, 1) && !queue.flushTick(), "no writes after join");
}

void checkTransientDelay()
{
	constexpr auto slots = rts::replay::kRecordingSlots;
	static_assert(slots >= 601, "allow an entire short battle of ordinary ticks");
	Probe probe;
	probe.bytes.resize(slots);
	ReplayWriteQueue<Sink, 8, slots> queue(Sink{&probe});
	if (!queue.start(4, 4)) { check(false, "delayed writer starts"); return; }
	for (std::size_t i = 0; i < slots; ++i) {
		const Byte value = static_cast<Byte>(i);
		if (!queue.append(&value, 1) || !queue.flushTick()) {
			check(false, "queue absorbs a blocked writer through its final slot");
			break;
		}
		if (i == 0) probe.entered.wait();
	}
	probe.release.count_down();
	check(queue.finish() && probe.calls == slots && probe.flushes == slots &&
		probe.written == slots, "stalled writer drains every tick and requested flush on close");
	for (std::size_t i = 0; i < slots; ++i)
		check(probe.bytes[i] == static_cast<Byte>(i), "delayed writes retain FIFO order");
}

void checkRecordingBacklog()
{
	using Queue = rts::replay::RecordingQueue<Sink, kMaxReplayCommandBytes>;
	static_assert(sizeof(Queue) < 600 * 1024, "flush capacity must not multiply the payload budget");
	constexpr unsigned ticks = 601;
	static_assert(ticks * 512U <= rts::replay::kRecordingBytes);
	Probe probe;
	probe.bytes.resize(ticks * 512U);
	auto queue = std::make_unique<Queue>(Sink{&probe});
	if (!queue->start(0, 0)) { check(false, "production backlog starts"); return; }
	std::vector<Byte> expected;
	expected.reserve(probe.bytes.size());
	std::array<Byte, 512> body;
	for (unsigned i = 0; i < ticks; ++i) {
		const unsigned count = 64 + (i * 53U) % 449U;
		body.fill(static_cast<Byte>(i));
		expected.insert(expected.end(), body.data(), body.data() + count);
		if (!queue->append(body.data(), count) || !queue->flushTick()) {
			check(false, "a stopped disk still accepts the complete 601-tick battle");
			break;
		}
		if (!i) probe.entered.wait();
	}
	probe.release.count_down();
	check(queue->finish() && probe.calls == ticks && probe.flushes == ticks &&
		probe.written == expected.size() && !std::memcmp(probe.bytes.data(), expected.data(), expected.size()),
		"production backlog drains every payload and flush in order");
}

void checkByteRing()
{
	// Eleven bytes wrap repeatedly long before the descriptor queue fills.
	Probe probe;
	ReplayWriteQueue<Sink, 8, 31, 11> queue(Sink{&probe});
	if (!queue.start(0, 0)) { check(false, "byte ring starts"); return; }
	probe.release.count_down();
	Byte payload[8];
	std::size_t size = 0;
	for (unsigned i = 0; i < 80; ++i) {
		const std::size_t length = 1 + i % sizeof(payload);
		for (std::size_t j = 0; j < length; ++j) payload[j] = static_cast<Byte>(size++);
		check(queue.append(payload, length) && queue.flushTick(), "wrap and drain partial byte spans");
		if (i % 8 == 0) check(queue.flushTick(), "empty boundaries remain separate");
	}
	check(queue.finish() && probe.calls == 80 && probe.flushes == 90 && probe.written == size,
		"each wrapped payload has one sink write and one flush");
	for (std::size_t i = 0; i < size; ++i)
		check(probe.bytes[i] == static_cast<Byte>(i), "byte-pressure order");
}

template<std::size_t Entries, std::size_t Bytes>
void checkFailure(Fault fault)
{
	Probe probe;
	probe.fault = fault;
	ReplayWriteQueue<Sink, 8, Entries, Bytes> queue(Sink{&probe});
	if (!queue.start(4, 4)) { check(false, "fault writer starts"); return; }
	const Byte data[] = {1, 2, 3, 4, 5, 6, 7, 8};
	check(queue.append(data, sizeof(data)) && queue.flushTick(), "first record admitted");
	probe.entered.wait();
	// A full byte or entry budget must retain the borrowed span until retirement.
	check(queue.append(data, sizeof(data)), "producer can assemble while consumer owns its slot");
	bool waited = false;
	std::thread release([&] {
		const ULONGLONG start = GetTickCount64();
		while (!(waited = queue.waitingForSpace()) && GetTickCount64() - start < 2000)
			std::this_thread::yield();
		probe.release.count_down();
	});
	check(!queue.flushTick(), "failed write releases backpressure and rejects the next slot");
	release.join();
	check(waited, "sink failure wakes the waiting producer under byte or descriptor pressure");
	check(!queue.finish() && !queue.finish() && probe.calls == 1,
		"failure survives join and no partial record is retried");
}

void checkLimit()
{
	Probe probe;
	probe.release.count_down();
	ReplayWriteQueue<Sink, 8, 2> queue(Sink{&probe});
	if (!queue.start(INT_MAX - 1, 4)) { check(false, "cursor limit writer starts"); return; }
	const Byte bytes[9] = {};
	check(!queue.append(bytes, sizeof(bytes)) && !queue.append(nullptr, 1) &&
		!queue.append(bytes, 2) && queue.append(bytes, 1) && !queue.append(bytes, 1),
		"invalid records and signed cursor overflow rejected without advancing");
	check(queue.finish() && queue.position() == INT_MAX && probe.written == 1,
		"exact signed cursor limit accepted");
}

void checkFile(FILE *file)
{
	epoch::ReplayHeader header;
	header.payloadByteCount = UINT64_MAX;
	auto encoded = epoch::Encode(header);
	check(std::fwrite(encoded.data(), 1, encoded.size(), file) == encoded.size() &&
		std::fflush(file) == 0, "unfinished container header written");
	constexpr int base = static_cast<int>(epoch::kHeaderSize);
	using Recording = rts::replay::RecordingQueue<rts::replay::ReplayStream, kMaxReplayCommandBytes>;
	auto writer = std::make_unique<Recording>(rts::replay::ReplayStream{file});
	auto& queue = *writer;
	if (!queue.start(base, base)) { check(false, "file writer starts"); return; }
	std::vector<Byte> expected;
	std::array<Byte, kMaxReplayCommandBytes> record{};
	for (unsigned i = 0; i != 501; ++i) {
		const auto result = BuildCanonicalReplayCommand(
			{i / 2, i == 500 ? kClearGameDataMessageType : 1001, -1, {}, {}}, record);
		check(result.ok() && queue.append(record.data(), result.bytesWritten), "encode native command");
		expected.insert(expected.end(), record.data(), record.data() + result.bytesWritten);
		record.fill(0xCC);
		if (i % 2) check(queue.flushTick(), "commit command tick");
	}
	check(queue.finish() && std::ftell(file) == queue.position(), "owner recovers exact file position");
	header.payloadByteCount = expected.size();
	header.payloadChecksum = epoch::CalculatePayloadChecksum(expected.data(), expected.size());
	encoded = epoch::Encode(header);
	check(std::fseek(file, 0, SEEK_SET) == 0 &&
		std::fwrite(encoded.data(), 1, encoded.size(), file) == encoded.size() &&
		std::fflush(file) == 0 && std::fseek(file, base, SEEK_SET) == 0, "owner can patch header after join");
	std::vector<Byte> bytes(expected.size());
	check(std::fread(bytes.data(), 1, bytes.size(), file) == bytes.size() && bytes == expected &&
		std::fgetc(file) == EOF && epoch::ValidatePayload(header, bytes.data(), bytes.size()).ok(),
		"all replay bytes and checksum match synchronous encoding");
	std::size_t offset = 0;
	for (unsigned i = 0; i != 501; ++i) {
		const auto parsed = ParseCanonicalReplayCommand(bytes.data() + offset, bytes.size() - offset);
		if (!parsed.ok()) { check(false, "replay parses"); return; }
		check(parsed.view.frame == i / 2 && parsed.view.messageType ==
			(i == 500 ? kClearGameDataMessageType : 1001), "frame and command order preserved");
		offset += parsed.bytesConsumed;
	}
	check(offset == bytes.size(), "complete payload consumed");
}
}

int main()
{
	checkOrdering();
	checkTransientDelay();
	checkRecordingBacklog();
	checkByteRing();
	checkLimit();
	for (const auto fault : {Fault::ShortWrite, Fault::Flush, Fault::StreamError}) {
		checkFailure<1, 32>(fault);
		checkFailure<4, 8>(fault);
	}
	wchar_t dir[MAX_PATH + 1] = {}, path[MAX_PATH + 1] = {};
	const DWORD length = GetTempPathW(MAX_PATH + 1, dir);
	if (!length || length > MAX_PATH - 14 || !GetTempFileNameW(dir, L"rpl", 0, path)) return 1;
	FILE *file = _wfopen(path, L"w+b");
	if (file) {
		checkFile(file);
		check(std::fclose(file) == 0, "owner closes stream");
	} else check(false, "open temporary replay stream");
	check(DeleteFileW(path) != FALSE, "remove temporary replay stream");
	return failures ? 1 : 0;
}
