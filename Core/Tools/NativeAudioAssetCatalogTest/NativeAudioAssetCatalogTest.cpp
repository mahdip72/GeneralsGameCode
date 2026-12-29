#include "AudioDevice/AudioAssetSource.h"
#if defined(_WIN64) && defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
#include "Lib/NativePerformance.h"
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <process.h>
#include <string>
#include <system_error>
#include <utility>

namespace
{
void check(bool condition, const char *message = "catalog assertion failed");

struct TestFailure
{
};

class MemoryVirtualAudioSource final : public AudioVirtualFileSource
{
public:
	MemoryVirtualAudioSource(std::string name, std::vector<std::uint8_t> bytes) :
		m_name(std::move(name)), m_bytes(std::move(bytes))
	{
	}

	Bool readFile(const AsciiString &fileName, std::vector<std::uint8_t> &bytes,
		std::string &identity) const override
	{
		if (fileName.str() == nullptr || (std::string(fileName.str()) != m_name
			&& (m_alias.empty() || std::string(fileName.str()) != m_alias))) {
			return FALSE;
		}
		++m_readCalls;
		bytes = m_bytes;
		identity = "archive:" + m_name;
		return TRUE;
	}
	UnsignedInt getReadCalls() const { return m_readCalls; }
	void setAlias(const std::string &alias) { m_alias = alias; }
	Bool matchesIdentity(const AsciiString &fileName, const void *identity) const override
	{
		return fileName.str() != nullptr && std::string(fileName.str()) == m_name
			&& identity == this;
	}

private:
	std::string m_name;
	std::string m_alias;
	std::vector<std::uint8_t> m_bytes;
	mutable UnsignedInt m_readCalls = 0;
};

class BudgetVirtualAudioSource final : public AudioVirtualFileSource
{
public:
	explicit BudgetVirtualAudioSource(std::vector<std::uint8_t> bytes) : m_bytes(std::move(bytes)) {}
	Bool readFile(const AsciiString &fileName, std::vector<std::uint8_t> &bytes,
		std::string &identity) const override
	{
		const std::string name = fileName.str() == nullptr ? "" : fileName.str();
		if (name.rfind("archive\\budget-", 0) != 0) return FALSE;
		++m_readCalls;
		bytes = m_bytes;
		identity = name;
		return TRUE;
	}
	UnsignedInt getReadCalls() const { return m_readCalls; }

private:
	std::vector<std::uint8_t> m_bytes;
	mutable UnsignedInt m_readCalls = 0;
};

void writeWaveFrames(const std::filesystem::path &path, UnsignedInt frames,
	UnsignedInt sampleRate = 48000, UnsignedShort channels = 2)
{
	const UnsignedInt bytesPerFrame = static_cast<UnsignedInt>(channels) * sizeof(Short);
	const UnsignedInt dataBytes = frames * bytesPerFrame;
	std::ofstream output(path, std::ios::binary | std::ios::trunc);
	check(output.good(), "real fixture opens for writing");
	auto writeU16 = [&output](UnsignedShort value) {
		output.put(static_cast<char>(value & 0xffU));
		output.put(static_cast<char>((value >> 8U) & 0xffU));
	};
	auto writeU32 = [&output](UnsignedInt value) {
		for (UnsignedInt shift = 0; shift < 32; shift += 8) {
			output.put(static_cast<char>((value >> shift) & 0xffU));
		}
	};
	output.write("RIFF", 4);
	writeU32(36U + dataBytes);
	output.write("WAVEfmt ", 8);
	writeU32(16U);
	writeU16(1U);
	writeU16(channels);
	writeU32(sampleRate);
	writeU32(sampleRate * bytesPerFrame);
	writeU16(static_cast<UnsignedShort>(bytesPerFrame));
	writeU16(16U);
	output.write("data", 4);
	writeU32(dataBytes);
	for (UnsignedInt frame = 0; frame < frames; ++frame) {
		for (UnsignedShort channel = 0; channel < channels; ++channel) {
			const Short sample = static_cast<Short>((frame + channel) % 32767U);
			writeU16(static_cast<UnsignedShort>(sample));
		}
	}
	check(output.good(), "real fixture is fully written");
}

void writeWaveFile(const std::filesystem::path &path, UnsignedInt durationMS,
	UnsignedInt sampleRate = 48000, UnsignedShort channels = 2)
{
	writeWaveFrames(path, durationMS * sampleRate / 1000U, sampleRate, channels);
}

std::vector<std::uint8_t> readBinaryFile(const std::filesystem::path &path)
{
	std::ifstream input(path, std::ios::binary | std::ios::ate);
	check(input.good(), "binary fixture opens for reading");
	const std::streamsize size = input.tellg();
	check(size > 0, "binary fixture has content");
	input.seekg(0, std::ios::beg);
	std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
	input.read(reinterpret_cast<char *>(bytes.data()), size);
	check(input.good(), "binary fixture is fully read");
	return bytes;
}

int runFFmpeg(const std::string &executable, const std::filesystem::path &input,
	const char *codec, const std::filesystem::path &output)
{
	const std::string inputPath = input.string();
	const std::string outputPath = output.string();
	const char *arguments[] = {
		executable.c_str(), "-y", "-v", "error", "-i", inputPath.c_str(),
		"-c:a", codec, outputPath.c_str(), nullptr
	};
	return static_cast<int>(_spawnv(_P_WAIT, executable.c_str(), arguments));
}

#if defined(RTS_NATIVE_AUDIO_HAS_FFMPEG_CLI)
void checkTransferredStream(const std::filesystem::path &root,
	const std::filesystem::path &path, bool uncompressed, bool prime = false)
{
	class TransferSource final : public AudioVirtualFileSource
	{
	public:
		explicit TransferSource(const std::vector<std::uint8_t> &source) : input(source) {}
		Bool readFile(const AsciiString &, std::vector<std::uint8_t> &, std::string &) const override
		{
			++copies;
			return FALSE;
		}
		Bool readStreamFile(const AsciiString &, std::vector<std::uint8_t> &bytes,
			std::string &identity, OwnedBytes &owned) const override
		{
			++transfers;
			owned.data = std::make_unique<char[]>(input.size());
			owned.size = input.size();
			std::memcpy(owned.data.get(), input.data(), input.size());
			identity = "archive:transferred";
			if (ambiguous) bytes.push_back(1);
			return TRUE;
		}

		const std::vector<std::uint8_t> &input;
		mutable unsigned transfers = 0, copies = 0;
		bool ambiguous = false;
	};

	const AsciiString name("archive\\transferred.wav"), base(root.string().c_str());
	const auto bytes = readBinaryFile(path);
	std::unique_ptr<AudioPcmStream> owned;
	{
		TransferSource source(bytes);
		FileAudioAssetSource adapter(base, &source);
#if defined(_M_X64) && !defined(_M_ARM64EC)
		if (prime) {
			check(adapter.primeVirtualStream(name) && !adapter.primeVirtualStream(name)
				&& source.transfers == 1U, "duplicate hints do not open the file twice");
		}
#endif
		check(adapter.openPcmStream(name, owned) && owned && adapter.getFileIdentity(name)
			&& source.transfers == (prime ? 2U : 1U) && !source.copies, "stream rechecks the live buffer and retains identity");
		std::unique_ptr<AudioPcmStream> other;
		check(!adapter.openPcmSampleStream(name, other) && !other && source.copies == 1U
			&& source.transfers == (prime ? 2U : 1U), "sample admission still uses the ordinary reader");
		source.ambiguous = true;
		check(!adapter.openPcmStream(name, other) && !other, "stream rejects two backing buffers");
	}

	// Continue decoding after both the virtual provider and the adapter are gone.
	MemoryVirtualAudioSource reference(name.str(), bytes);
	FileAudioAssetSource ordinary(base, &reference);
	std::unique_ptr<AudioPcmStream> copied;
	check(ordinary.openPcmStream(name, copied) && copied && owned->durationMS() == copied->durationMS());
	const UnsignedInt requests[] = { 48000U, 48000U, 7U, 2311U };
	std::size_t offset = 44U;
	for (unsigned i = 0; ; ++i) {
		check(i < 24U, "transferred stream reaches EOF");
		AudioPcmChunk a, b;
		const Bool read = owned->readPcm(a, requests[i % 4]);
		check(read == copied->readPcm(b, requests[i % 4]) && owned->isEnded() == copied->isEnded()
			&& a.sampleRate == b.sampleRate && a.channels == b.channels && a.format == b.format
			&& a.sourceChannels == b.sourceChannels && a.startSample == b.startSample
			&& a.frameCount == b.frameCount && a.generation == b.generation && a.sequence == b.sequence
			&& a.discontinuity == b.discontinuity && a.data == b.data,
			"transferred and copied PCM match across packet boundaries");
		if (!read) {
			check(owned->isEnded() && (!uncompressed || offset == bytes.size()));
			break;
		}
		if (uncompressed) {
			check(a.frameCount && a.data.size() == 4U * a.frameCount && offset + a.data.size() <= bytes.size()
				&& a.startSample == static_cast<std::int64_t>((offset - 44U) / 4U)
				&& std::equal(a.data.begin(), a.data.end(), bytes.begin() + offset),
				"split and rejoined PCM matches the original 48 kHz stereo payload");
			offset += a.data.size();
		}
	}
#if defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
	TransferSource source(bytes);
	FileAudioAssetSource adapter(base, &source);
	AudioPcmChunk chunk;
	check(adapter.openPcmStream(name, owned) && owned && owned->readPcm(chunk, 7U));
	NativeAudioAssetSourceTestHook::failFFmpegReadFrameAfter(1U);
	const Bool read = owned->readPcm(chunk, 48000U);
	NativeAudioAssetSourceTestHook::clearFFmpegReadFrameFailure();
	check(!read && !chunk.frameCount && chunk.data.empty() && !owned->isEnded(),
		"packet failure discards pending PCM and does not signal EOF");
#endif
}

#if defined(_M_X64) && !defined(_M_ARM64EC) && defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
void checkPrimeAdmission(const std::filesystem::path &root, const std::filesystem::path &path)
{
	const AsciiString name("prime.wav"), base(root.string().c_str());
	auto bytes = readBinaryFile(path);
	MemoryVirtualAudioSource source(name.str(), bytes);
	FileAudioAssetSource adapter(base, &source);
	auto start = [&](bool hit) {
		std::unique_ptr<AudioPcmStream> stream;
		check(adapter.openPcmStream(name, stream) && stream);
		// An already decoded prefix can still satisfy this request if all
		// further packet reads fail. A fresh decoder cannot.
		NativeAudioAssetSourceTestHook::failFFmpegReadFrameAfter(0U);
		AudioPcmChunk chunk;
		const bool read = stream->readForPlayback(chunk, 48000U);
		NativeAudioAssetSourceTestHook::clearFFmpegReadFrameFailure();
		check(read == hit && chunk.frameCount == (hit ? 48000U : 0U),
			"only a matching one-shot hint bypasses the first packet reads");
	};
	check(adapter.primeVirtualStream(name));
	start(true);
	start(false);
	check(source.getReadCalls() == 3U, "live virtual input was checked on both opens");

	check(adapter.primeVirtualStream(name));
	adapter.invalidateSamplePcmCache();
	start(false);
	check(adapter.primeVirtualStream(name));
	adapter.setVirtualFileSource(&source);
	start(false);

	check(adapter.primeVirtualStream(name));
	bytes.back() ^= 1U;
	source = MemoryVirtualAudioSource(name.str(), bytes);
	start(false); // Same name, identity, length and initial PCM, changed last byte.
	check(adapter.primeVirtualStream(name));
	writeWaveFile(root / "prime.wav", 125U);
	std::unique_ptr<AudioPcmStream> stream;
	check(adapter.openPcmStream(name, stream) && stream && stream->durationMS() == 125.0f
		&& !adapter.primeVirtualStream(name), "loose override wins over a prepared virtual stream");
	stream.reset();
	MemoryVirtualAudioSource shortInput("short-prime.wav", readBinaryFile(root / "prime.wav"));
	FileAudioAssetSource shortSource(base, &shortInput);
	const AsciiString shortName("short-prime.wav");
	check(!shortSource.primeVirtualStream(shortName) && shortSource.openPcmStream(shortName, stream)
		&& stream && stream->durationMS() == 125.0f, "short inputs keep the normal decode path");
	stream.reset();
	std::filesystem::remove(root / "prime.wav");
	adapter.invalidateSamplePcmCache();
	NativeAudioAssetSourceTestHook::failFFmpegReadFrameAfter(0U);
	const bool failedPrime = adapter.primeVirtualStream(name);
	NativeAudioAssetSourceTestHook::clearFFmpegReadFrameFailure();
	check(!failedPrime && adapter.openPcmStream(name, stream) && stream,
		"failed speculative decode does not poison the next open");
	AudioPcmChunk chunk;
	check(stream->readPcm(chunk, 48000U) && chunk.frameCount == 48000U);
	for (unsigned i = 0; i != 5; ++i) {
		const std::string alias = "alias" + std::to_string(i) + ".wav";
		source.setAlias(alias);
		check(adapter.primeVirtualStream(AsciiString(alias.c_str())) == (i < 4),
			"at most four prepared decoders per source");
	}
}
#endif

std::uint64_t consumePcmStream(AudioPcmStream &stream)
{
	std::uint64_t expectedStart = 0;
	UnsignedInt readCount = 0;
	for (;;) {
		AudioPcmChunk chunk;
		if (!stream.readPcm(chunk, 48000U)) {
			break;
		}
		check(chunk.sampleRate == 48000U && chunk.channels == 2U
			&& chunk.format == AudioPcmFormat::SIGNED_16_INTERLEAVED_LITTLE_ENDIAN
			&& chunk.frameCount > 0U && chunk.frameCount <= 48000U,
			"persistent PCM stream returns bounded shipping chunks");
		check(chunk.startSample == static_cast<std::int64_t>(expectedStart),
			"persistent PCM stream preserves contiguous sample offsets");
		check(chunk.data.size() == static_cast<std::size_t>(chunk.frameCount)
			* 2U * sizeof(Short), "persistent PCM stream returns complete frames");
		expectedStart += chunk.frameCount;
		check(++readCount <= 16U, "persistent PCM stream remains bounded at EOF");
	}
	check(readCount >= 4U, "persistent PCM stream consumes multiple sequential chunks");
	return expectedStart;
}
#endif
}

namespace
{
void check(bool condition, const char *message)
{
	if (!condition) {
		std::fprintf(stderr, "FAIL: %s\n", message);
		std::fflush(stderr);
		throw TestFailure{};
	}
}

class FixtureDirectory
{
public:
	explicit FixtureDirectory(std::filesystem::path path) : m_path(std::move(path)) {}
	~FixtureDirectory()
	{
		std::error_code cleanupError;
		std::filesystem::remove_all(m_path, cleanupError);
	}
	const std::filesystem::path &path() const { return m_path; }

private:
	std::filesystem::path m_path;
};

#if defined(_WIN64) && defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
struct SampleRecycleOption
{
	char *saved = nullptr;
	SampleRecycleOption()
	{
		std::size_t size = 0;
		check(_dupenv_s(&saved, &size, "RTS_AUDIO_RECYCLE") == 0);
		check(_putenv_s("RTS_AUDIO_RECYCLE", "1") == 0);
	}
	~SampleRecycleOption()
	{
		_putenv_s("RTS_AUDIO_RECYCLE", saved ? saved : "");
		std::free(saved);
	}
};

void checkSampleBlocks(const std::filesystem::path &root)
{
	const auto path = root / "blocks.wav";
	writeWaveFrames(path, 97001);
	const AsciiString base(root.string().c_str()), first("archive\\budget-first.wav"), second("archive\\budget-second.wav");
	BudgetVirtualAudioSource archive(readBinaryFile(path));
	constexpr std::size_t budget = 97001 * 4 + 128;
	AudioPcmChunk retained;
	std::vector<std::uint8_t> expected;
	{
		SampleRecycleOption option;
		FileAudioAssetSource samples(base, &archive), original(base, &archive);
		samples.setSamplePcmCacheBudget(budget);
		check(_putenv_s("RTS_AUDIO_RECYCLE", "0") == 0);
		original.setSamplePcmCacheBudget(budget);
		std::unique_ptr<AudioPcmStream> a, b, reference;
		check(samples.openPcmSampleStream(first, a) && samples.openPcmSampleStream(first, b)
			&& original.openPcmSampleStream(first, reference) && archive.getReadCalls() == 2);
		check(a->durationMS() == reference->durationMS() && a->sampleRate() == reference->sampleRate());
		for (unsigned i = 0; i < 3; ++i) {
			AudioPcmChunk x, y, copy;
			check(a->readForPlayback(x, 48000) && b->readForPlayback(y, 48000)
				&& reference->readForPlayback(copy, 48000));
			check(x.cached && y.cached && !copy.cached && x.data.empty() && x.bytes() == y.bytes()
				&& x.byteSize() == copy.data.size() && x.byteSize() == y.byteSize()
				&& std::equal(copy.data.begin(), copy.data.end(), x.bytes())
				&& x.frameCount == copy.frameCount && x.startSample == copy.startSample
				&& x.sourceChannels == copy.sourceChannels && x.channels == copy.channels
				&& x.format == copy.format && x.sampleRate == copy.sampleRate,
				"concurrent voices reuse exactly the reference bytes and frame boundaries");
			if (!i) {
				retained = std::move(x);
				expected = std::move(copy.data);
			}
		}
		check(a->isEnded() && b->isEnded() && reference->isEnded());
		check(samples.openPcmSampleStream(first, a) && samples.openPcmSampleStream(first, b)
			&& original.openPcmSampleStream(first, reference));
		for (const auto count : { 17U, 48000U, 48000U, 48000U }) {
			AudioPcmChunk x, y, copy;
			check(a->readPcm(x, count) && b->readForPlayback(y, count) && reference->readPcm(copy, count)
				&& !x.cached && !y.cached && x.data == copy.data && y.data == copy.data
				&& x.startSample == copy.startSample && y.startSample == copy.startSample,
				"writable reads spanning two immutable blocks remain independent");
		}
		check(a->isEnded() && b->isEnded() && reference->isEnded());
		std::unique_ptr<AudioPcmStream> other;
		check(samples.openPcmSampleStream(second, other) && samples.openPcmSampleStream(second, other)
			&& archive.getReadCalls() == 4, "live streams keep their full sample budget charge");
		a.reset();
		b.reset();
		check(samples.openPcmSampleStream(second, other) && samples.openPcmSampleStream(second, other)
			&& archive.getReadCalls() == 5, "one queued block does not pin the entire evicted asset");
		samples.invalidateSamplePcmCache();
	}
	check(retained.byteSize() == expected.size() && std::equal(expected.begin(), expected.end(), retained.bytes()),
		"playback bytes remain valid after eviction and source destruction");
}

void checkPcmProbeLimit(const std::filesystem::path &root, const std::filesystem::path &ima)
{
	using namespace NativeAudioAssetSourceTestHook;
	struct RestoreOption {
		char *saved = nullptr;
		char *sample = nullptr;
		char *wave = nullptr;
		const bool native = rts::performance::UseNativeDefaults();
		~RestoreOption()
		{
			_putenv_s("RTS_PCM_STREAM", saved ? saved : "");
			_putenv_s("RTS_AUDIO_SAMPLE", sample ? sample : "");
			_putenv_s("RTS_AUDIO_WAVE", wave ? wave : "");
			rts::performance::UseNativeDefaults() = native;
			std::free(wave);
			std::free(sample);
			std::free(saved);
		}
	} option;
	std::size_t length = 0;
	check(_dupenv_s(&option.saved, &length, "RTS_PCM_STREAM") == 0);
	check(_dupenv_s(&option.sample, &length, "RTS_AUDIO_SAMPLE") == 0);
	check(_dupenv_s(&option.wave, &length, "RTS_AUDIO_WAVE") == 0);
	check(_putenv_s("RTS_AUDIO_WAVE", "") == 0);
	check(_putenv_s("RTS_AUDIO_SAMPLE", "0") == 0);
	const AsciiString base(root.string().c_str());
	const AsciiString name("archive\\effect.wav");
	auto compare = [&](const std::vector<std::uint8_t> &bytes, bool eligible, bool cached = false,
		bool direct = false) {
		MemoryVirtualAudioSource archive(name.str(), bytes);
		FileAudioAssetSource reference(base, &archive), candidate(base, &archive);
		if (cached) {
			reference.setSamplePcmCacheBudget(1024U * 1024U);
			candidate.setSamplePcmCacheBudget(1024U * 1024U);
		}
		std::unique_ptr<AudioPcmStream> a, b;
		const unsigned before = limitedPcmProbes();
#if defined(_M_X64) && !defined(_M_ARM64EC)
		const unsigned waveBefore = fastWaveOpens();
		direct = direct && supportsFastWave();
#endif
		check(_putenv_s("RTS_PCM_STREAM", "0") == 0);
		const Bool ordinary = reference.openPcmSampleStream(name, a);
		check(limitedPcmProbes() == before);
#if defined(_M_X64) && !defined(_M_ARM64EC)
		check(fastWaveOpens() == waveBefore);
#endif
		check(_putenv_s("RTS_PCM_STREAM", "1") == 0);
		check(candidate.openPcmSampleStream(name, b) == ordinary);
		const unsigned expected = before + (!direct && eligible && supportsPcmProbeLimit() ? 1U : 0U);
		check(limitedPcmProbes() == expected, "PCM probe selection matches the RIFF and runtime");
#if defined(_M_X64) && !defined(_M_ARM64EC)
		check(fastWaveOpens() == waveBefore + (direct ? 1U : 0U),
			"direct packets require a verified sample, runtime and explicit opt-in");
#endif
		if (!ordinary) {
			check(!eligible && !a && !b, "invalid RIFF rejected without a stream");
			return;
		}
		check(a && b && a->durationMS() == b->durationMS() && a->sampleRate() == b->sampleRate());
		if (cached) {
			check(candidate.openPcmSampleStream(name, b) && archive.getReadCalls() == 2
				&& limitedPcmProbes() == expected, "cached PCM reopens without an archive read or probe");
		}
		const UnsignedInt requests[] = { 1, 257, 4199, 1, 8192, 48000 };
		for (unsigned i = 0; ; ++i) {
			check(i < 24, "PCM probe comparison reaches EOF");
			AudioPcmChunk x, y;
			const auto request = requests[i % std::size(requests)];
			const Bool read = a->readPcm(x, request);
			check(read == b->readPcm(y, request) && a->isEnded() == b->isEnded()
				&& x.sampleRate == y.sampleRate && x.channels == y.channels
				&& x.sourceChannels == y.sourceChannels && x.format == y.format
				&& x.frameCount == y.frameCount && x.startSample == y.startSample
				&& x.generation == y.generation && x.sequence == y.sequence
				&& x.discontinuity == y.discontinuity && x.data == y.data,
				"sample readers yield identical PCM, sequence, EOF and timing");
			if (!read) {
				check(a->isEnded());
				break;
			}
		}
	};

	const auto path = root / "effect.wav";
	writeWaveFrames(path, 44103, 44100, 2);
	compare(readBinaryFile(path), true);
	writeWaveFrames(path, 22051, 22050, 1);
	auto mono = readBinaryFile(path);
	mono.insert(mono.end(), { 'L','I','S','T',16,0,0,0,'I','N','F','O',
		'I','S','F','T',3,0,0,0,'f','x',0,0 });
	const unsigned riffSize = static_cast<unsigned>(mono.size() - 8);
	for (unsigned i = 0; i < 4; ++i) mono[4 + i] = static_cast<std::uint8_t>(riffSize >> (8 * i));
	compare(mono, true);
	compare(mono, true, true);
	compare(readBinaryFile(ima), false);
	auto ambiguous = mono;
	ambiguous[44] = 0xff;
	ambiguous[45] = 0xfb;
	compare(ambiguous, false);
	ambiguous = mono;
	ambiguous[12000] = 0x7f;
	ambiguous[12001] = 0xfe;
	ambiguous[12002] = 0x80;
	ambiguous[12003] = 0x01;
	compare(ambiguous, false);
	ambiguous = mono;
	ambiguous[4] ^= 1;
	compare(ambiguous, false);
	ambiguous = mono;
	ambiguous[28] ^= 1;
	compare(ambiguous, false);
	ambiguous = mono;
	ambiguous[ambiguous.size() - 8] = 20;
	compare(ambiguous, false); // An INFO subchunk extends beyond its LIST.

#if defined(_M_X64) && !defined(_M_ARM64EC)
	auto put32 = [](std::vector<std::uint8_t> &bytes, std::size_t at, unsigned value) {
		for (unsigned i = 0; i != 4; ++i)
			bytes[at + i] = static_cast<std::uint8_t>(value >> (8 * i));
	};
	auto broadcast = mono;
	const auto tail = broadcast.size();
	auto append = [&](const char *name, unsigned n) {
		const auto offset = broadcast.size();
		broadcast.resize(offset + 8 + n);
		std::memcpy(broadcast.data() + offset, name, 4);
		put32(broadcast, offset + 4, n);
	};
	append("bext", 602);
	append("minf", 16);
	append("elmo", 338);
	append("regn", 92);
	append("ovwf", 4);
	append("umid", 24);
	put32(broadcast, 4, static_cast<unsigned>(broadcast.size() - 8));

	// The native game selects the fast path unless explicitly disabled.
	check(_putenv_s("RTS_AUDIO_SAMPLE", "1") == 0);
	rts::performance::UseNativeDefaults() = false;
	compare(broadcast, false);
	rts::performance::UseNativeDefaults() = true;
	check(_putenv_s("RTS_AUDIO_SAMPLE", "") == 0);
	compare(broadcast, true);
	check(_putenv_s("RTS_AUDIO_SAMPLE", "0") == 0);
	compare(broadcast, false);
	check(_putenv_s("RTS_AUDIO_SAMPLE", "10") == 0);
	compare(broadcast, false);
	check(_putenv_s("RTS_AUDIO_SAMPLE", "1") == 0);
	compare(broadcast, true);
	compare(broadcast, true, true);
	{
		MemoryVirtualAudioSource failing(name.str(), broadcast);
		FileAudioAssetSource samples(base, &failing);
		samples.setSamplePcmCacheBudget(1024U * 1024U);
		std::unique_ptr<AudioPcmStream> stream;
		AudioPcmChunk part;
		failFFmpegReadFrameAfter(1);
		const Bool opened = samples.openPcmSampleStream(name, stream);
		const Bool delivered = opened && stream && stream->readPcm(part, 48000U);
		clearFFmpegReadFrameFailure();
		check(opened && stream && !delivered && !stream->isEnded() && part.data.empty(),
			"interrupted fill reopens without publishing partial PCM or clean EOF");
		const auto reads = failing.getReadCalls();
		stream.reset();
		check(samples.openPcmSampleStream(name, stream) && samples.openPcmSampleStream(name, stream)
			&& failing.getReadCalls() == reads + 1 && stream && stream->readPcm(part, 48000U),
			"a clean retry decodes once and then reuses the completed sample");
	}
	compare(readBinaryFile(ima), false);
	ambiguous = broadcast;
	ambiguous[tail + 8 + 346] = 1; // Different broadcast extension version.
	compare(ambiguous, false);
	ambiguous = broadcast;
	ambiguous[tail + 610] ^= 1; // Unknown metadata tag.
	compare(ambiguous, false);
	ambiguous = broadcast;
	put32(ambiguous, ambiguous.size() - 28, 22); // Valid, shorter umid.
	ambiguous.resize(ambiguous.size() - 2);
	put32(ambiguous, 4, static_cast<unsigned>(ambiguous.size() - 8));
	compare(ambiguous, false);

	// Silence may end with a negative S16 sample. Keep possible ADTS and
	// MPEG headers on the ordinary demuxer path, even after zero padding.
	auto samples = mono;
	put32(samples, 44, 0x0000ffff);
	compare(samples, true);
	put32(samples, 44, 0x8050f1ff);
	compare(samples, false);
	put32(samples, 44, 0);
	put32(samples, 48, 0x000100ff);
	compare(samples, true, true);
	put32(samples, 48, 0x0090fbff);
	compare(samples, false);

	const unsigned sync[] = {
		0x0180fe7fU, 0x80017ffeU, 0x00e8ff1fU, 0xe8001fffU, 0x25205864U, 0xba6f72f8U
	};
	for (unsigned lane = 0; lane < 16; ++lane) {
		samples = mono;
		put32(samples, 44 + 1024 + lane, sync[(lane / 2) % 6]);
		compare(samples, false);
	}
	samples = mono;
	put32(samples, 44 + 22051 * 2 - 4, sync[5]); // Last scalar start.
	compare(samples, false);
	put32(samples, 44 + 22051 * 2 - 4, sync[5] ^ 0x01000000);
	compare(samples, true); // A two-byte prefix alone does not disqualify PCM.

	const auto wave = root / "wave-packets.wav";
	writeWaveFrames(wave, 97664, 44100, 1);
	auto pcm = readBinaryFile(wave);
	for (std::size_t i = 47; i < pcm.size(); i += 4) pcm[i] ^= 0x80; // Both polarities.
	compare(pcm, true); // Absent switch, even with native defaults.
	check(_putenv_s("RTS_AUDIO_WAVE", "10") == 0);
	compare(pcm, true);
	check(_putenv_s("RTS_AUDIO_WAVE", "1") == 0);
	rts::performance::UseNativeDefaults() = false;
	compare(pcm, true);
	rts::performance::UseNativeDefaults() = true;
	compare(pcm, true, false, true);
	compare(pcm, true, true, true);
	for (const unsigned rate : { 22050U, 44100U }) {
		const unsigned packet = rate == 22050 ? 2048U : 4096U;
		for (const auto frames : { 2U, 37U, packet - 1, packet, packet + 1, 4 * packet + 31 }) {
			writeWaveFrames(wave, frames, rate, 2);
			compare(readBinaryFile(wave), true, false, true);
		}
	}
	auto clean = readBinaryFile(path); // 22050 Hz mono without the test LIST.
	compare(clean, true, false, true);
	clean.insert(clean.end(), broadcast.begin() + tail, broadcast.end());
	put32(clean, 4, static_cast<unsigned>(clean.size() - 8));
	compare(clean, true, false, true);
	compare(mono, true); // LIST still goes through the demuxer.
	compare(readBinaryFile(ima), false);
	auto invalid = pcm;
	put32(invalid, 44 + 103, 0x4e1ff872); // One possible IEC 61937 sync.
	compare(invalid, true);
	put32(invalid, 44 + 103, sync[0]);
	compare(invalid, false);
	invalid = pcm;
	put32(invalid, 40, 0xffffffffU);
	compare(invalid, false);
	invalid = pcm;
	invalid[32] = 4; // Incorrect block alignment for mono, still a whole number of blocks.
	compare(invalid, false);
	writeWaveFrames(wave, 1, 22050, 1);
	compare(readBinaryFile(wave), false); // Too short to exclude a sync word.
	{
		MemoryVirtualAudioSource archive(name.str(), pcm);
		FileAudioAssetSource source(base, &archive);
		std::unique_ptr<AudioPcmStream> stream;
		const auto before = fastWaveOpens();
		check(source.openPcmStream(name, stream) && fastWaveOpens() == before);
		check(source.openPcmSampleStream(AsciiString("effect.wav"), stream) && fastWaveOpens() == before);
		check(source.openPcmSampleStream(name, stream));
		failFFmpegReadFrameAfter(1);
		AudioPcmChunk part;
		const Bool delivered = stream->readPcm(part, 48000U);
		clearFFmpegReadFrameFailure();
		check(!delivered && !stream->isEnded() && part.data.empty(),
			"an interrupted direct packet never becomes partial PCM or clean EOF");
	}
	check(_putenv_s("RTS_AUDIO_WAVE", "0") == 0);
#endif

	MemoryVirtualAudioSource archive(name.str(), mono);
	FileAudioAssetSource source(base, &archive);
	std::unique_ptr<AudioPcmStream> stream;
	const unsigned before = limitedPcmProbes();
	check(source.openPcmStream(name, stream) && limitedPcmProbes() == before,
		"non-sample streams keep ordinary probing");
	check(source.openPcmSampleStream(AsciiString("effect.wav"), stream) && limitedPcmProbes() == before,
		"loose sample overrides keep ordinary probing");
	check(source.openPcmSampleStream(name, stream));
	failFFmpegReadFrameAfter(1);
	AudioPcmChunk failed;
	const Bool read = stream->readPcm(failed, 48000U);
	clearFFmpegReadFrameFailure();
	check(!read && failed.data.empty() && !stream->isEnded(), "PCM packet failure is not partial success or EOF");
}

struct ScopedRootGuardOption
{
	char *saved = nullptr;
	char *savedSubmit = nullptr;
	explicit ScopedRootGuardOption(bool enabled, bool submit = false)
	{
		std::size_t count = 0;
		check(_dupenv_s(&saved, &count, "RTS_AUDIO_ROOT_GUARD") == 0);
		check(_dupenv_s(&savedSubmit, &count, "RTS_AUDIO_SUBMIT") == 0);
		check(_putenv_s("RTS_AUDIO_ROOT_GUARD", enabled ? "1" : "0") == 0);
		check(_putenv_s("RTS_AUDIO_SUBMIT", submit ? "1" : "0") == 0);
	}
	~ScopedRootGuardOption()
	{
		_putenv_s("RTS_AUDIO_ROOT_GUARD", saved ? saved : "");
		_putenv_s("RTS_AUDIO_SUBMIT", savedSubmit ? savedSubmit : "");
		std::free(saved);
		std::free(savedSubmit);
	}
};

void checkMissingAudioRoot(const std::filesystem::path &root, bool submit = false)
{
	using namespace NativeAudioAssetSourceTestHook;
	struct RestoreDirectory {
		std::filesystem::path original = std::filesystem::current_path();
		~RestoreDirectory()
		{
			std::error_code ignored;
			std::filesystem::current_path(original, ignored);
		}
	} restore;
	const auto game = root / "packaged";
	const auto alternate = root / "alternate";
	const auto data = game / "Data";
	const auto sounds = data / "Audio" / "Sounds";
	std::filesystem::create_directories(data);
	std::filesystem::create_directories(alternate / "Data" / "Audio" / "Sounds");
	writeWaveFile(alternate / "Data" / "Audio" / "Sounds" / "guard.wav", 75U);
	std::filesystem::current_path(game);
	const AsciiString name("Data\\Audio\\Sounds\\guard.wav");
	MemoryVirtualAudioSource archive(name.str(), readBinaryFile(root / "main.wav"));
	std::unique_ptr<AudioPcmStream> pinnedArchive, pinnedLoose;
	const auto initialHandles = rootGuardHandles();
	{
		ScopedRootGuardOption option(true, submit);
		FileAudioAssetSource source(AsciiString("Data\\Audio"), &archive);
		source.setSamplePcmCacheBudget(512U * 1024U);
		const auto play = [&](Real duration) {
			std::unique_ptr<AudioPcmStream> stream;
			check(source.openPcmSampleStream(name, stream) && stream && stream->durationMS() == duration,
				"cached sample follows the live packaged audio root");
			return stream;
		};
		const auto verified = verifiedArchivePrefixes();
		const auto reused = reusedArchivePrefixes();
		pinnedArchive = play(350.0f);
		const auto initialProof = verifiedArchivePrefixes();
		check(reusedArchivePrefixes() == reused, "first resolution checks the actual root");
		const auto lookups = rootGuardLookups();
		const auto hits = rootGuardHits();
		for (unsigned i = 0; i < 8; ++i) play(350.0f);
		check(rootGuardLookups() == lookups + 8 && archive.getReadCalls() == 1,
			"archive hits consult the shared root guard");
		// Unsupported drives, inaccessible parents and linked temp directories
		// deliberately fall back to full validation on every hit.
		if (rootGuardHandles() != initialHandles)
			check(rootGuardHits() > hits, "armed notifications establish a missing-root proof");
		std::printf("Audio root guard: %u of 8 hits guarded, %u active notifications\n",
			rootGuardHits() - hits, rootGuardHandles() - initialHandles);
		const AsciiString other("Data\\Audio\\Sounds\\other.wav");
		archive.setAlias(other.str());
		std::unique_ptr<AudioPcmStream> stream;
		check(source.openPcmSampleStream(other, stream) && stream->durationMS() == 350.0f
			&& archive.getReadCalls() == 2, "a new name still reads its own archive member");
		if (!submit) check(verifiedArchivePrefixes() == verified && reusedArchivePrefixes() == reused);
		else if (initialProof == verified + 1 && verifiedArchivePrefixes() == initialProof &&
			rootGuardHandles() != initialHandles)
			check(reusedArchivePrefixes() == reused + 1, "reuse the verified missing parent for a fresh sample");
		std::printf("Audio archive prefix: %u established, %u reused\n",
			verifiedArchivePrefixes() - verified, reusedArchivePrefixes() - reused);
		const auto after = reusedArchivePrefixes();
		const AsciiString escape("Data\\Audio\\Sounds\\..\\..\\outside.wav");
		archive.setAlias(escape.str());
		check(!source.openPcmSampleStream(escape, stream) && !stream && archive.getReadCalls() == 2
			&& reusedArchivePrefixes() == after, "a verified parent never admits traversal");
		std::filesystem::create_directories(sounds);
		const AsciiString fresh("Data\\Audio\\Sounds\\fresh.wav");
		archive.setAlias(fresh.str());
		writeWaveFile(sounds / "fresh.wav", 75U);
		writeWaveFile(sounds / "other.wav", 125U);
		check(source.openPcmSampleStream(fresh, stream) && stream->durationMS() == 75.0f
			&& source.openPcmSampleStream(other, stream) && stream->durationMS() == 125.0f
			&& archive.getReadCalls() == 2 && reusedArchivePrefixes() == after,
			"a newly created root overrides both fresh and previously cached names");
		stream.reset();
		std::filesystem::remove(sounds / "other.wav");
		std::filesystem::remove(sounds / "fresh.wav");
		writeWaveFile(sounds / "guard.wav", 125U);
		pinnedLoose = play(125.0f);
		std::filesystem::remove(sounds / "guard.wav");
		std::filesystem::remove(sounds);
		std::filesystem::remove(data / "Audio");
		play(350.0f);
		play(350.0f);

		// Replace the watched directory itself, keeping the old one alive.
		std::filesystem::rename(data, game / "previous");
		std::filesystem::create_directories(sounds);
		writeWaveFile(sounds / "guard.wav", 125U);
		play(125.0f);
		std::filesystem::rename(data, game / "replacement");
		std::filesystem::rename(game / "previous", data);
		play(350.0f);
		play(350.0f);
		std::filesystem::current_path(alternate);
		play(75.0f);
		std::filesystem::current_path(game);
		play(350.0f);
		play(350.0f);

		std::filesystem::rename(data, game / "empty");
		play(350.0f);
		std::error_code error;
		std::filesystem::create_directory_symlink(alternate / "Data", data, error);
		if (!error) {
			play(75.0f);
			std::filesystem::remove(data);
		}
		std::filesystem::rename(game / "empty", data);
		play(350.0f);
		play(350.0f);
		source.invalidateSamplePcmCache();
		check(rootGuardHandles() == initialHandles, "invalidation closes all directory watches");
		const auto beforeReopen = reusedArchivePrefixes();
		play(350.0f);
		check(reusedArchivePrefixes() == beforeReopen, "invalidation discards verified prefixes");
		play(350.0f);
		source.setSamplePcmCacheBudget(0);
		check(rootGuardHandles() == initialHandles, "zero budget releases directory watches");
		source.setSamplePcmCacheBudget(512U * 1024U);
		play(350.0f);
		play(350.0f);
		source.setVirtualFileSource(&archive);
		check(rootGuardHandles() == initialHandles, "changing providers releases directory watches");
		play(350.0f);
		play(350.0f);
	}
	check(rootGuardHandles() == initialHandles, "source destruction releases directory watches");
	AudioPcmChunk original, replacement;
	check(pinnedArchive->readPcm(original, 48000U) && pinnedArchive->isEnded() &&
		pinnedLoose->readPcm(replacement, 48000U) && pinnedLoose->isEnded() &&
		original.frameCount == 16800U && replacement.frameCount == 6000U,
		"pinned archive and override PCM outlive their cache and directory watches");
}

void checkLiveSampleOverrides(const std::filesystem::path &root)
{
	ScopedRootGuardOption option(false);
	struct RestoreDirectory {
		std::filesystem::path original = std::filesystem::current_path();
		~RestoreDirectory()
		{
			std::error_code ignored;
			std::filesystem::current_path(original, ignored);
		}
	} restore;
	std::filesystem::current_path(root);
	const auto audio = root / "Data" / "Audio";
	std::filesystem::create_directories(audio.parent_path());
	const auto sounds = audio / "Sounds";
	const auto path = sounds / "hit.wav";
	const AsciiString name("Data\\Audio\\Sounds\\hit.wav");
	const AsciiString base("Data\\Audio");
	MemoryVirtualAudioSource archive(name.str(), readBinaryFile(root / "main.wav"));
	MemoryVirtualAudioSource referenceArchive(name.str(), readBinaryFile(root / "main.wav"));
	FileAudioAssetSource fast(base, &archive);
	FileAudioAssetSource reference(base, &referenceArchive);
	char *saved = nullptr;
	std::size_t count = 0;
	check(_dupenv_s(&saved, &count, "RTS_AUDIO_ASSET_FAST") == 0);
	check(_putenv_s("RTS_AUDIO_ASSET_FAST", "0") == 0);
	reference.setSamplePcmCacheBudget(512U * 1024U);
	check(_putenv_s("RTS_AUDIO_ASSET_FAST", "1") == 0);
	fast.setSamplePcmCacheBudget(512U * 1024U);
	check(_putenv_s("RTS_AUDIO_ASSET_FAST", saved ? saved : "") == 0);
	std::free(saved);

	auto compare = [&](Real duration) {
		std::unique_ptr<AudioPcmStream> original, candidate;
		check(reference.openPcmSampleStream(name, original) && fast.openPcmSampleStream(name, candidate)
			&& original->durationMS() == duration && candidate->durationMS() == duration
			&& archive.getReadCalls() == referenceArchive.getReadCalls(),
			"live audio lookup matches the reference source and archive reads");
		AudioPcmChunk left, right;
		check(original->readPcm(left, 48000U) && candidate->readPcm(right, 48000U)
			&& left.data == right.data && left.sourceChannels == right.sourceChannels
			&& original->isEnded() && candidate->isEnded(), "live sample PCM matches through EOF");
		return std::move(right.data);
	};
	const auto initial = compare(350.0f);
	const auto archiveHits = NativeAudioAssetSourceTestHook::fastArchiveHits();
	compare(350.0f);
	std::filesystem::create_directories(sounds);
	compare(350.0f);
	check(NativeAudioAssetSourceTestHook::fastArchiveHits() == archiveHits + 2
		&& archive.getReadCalls() == 1, "missing directory and missing leaf take the fast archive path");
	std::unique_ptr<AudioPcmStream> pinned;
	check(fast.openPcmSampleStream(name, pinned));
	writeWaveFile(path, 125U);
	const auto original = compare(125.0f);
	const auto looseHits = NativeAudioAssetSourceTestHook::fastLooseHits();
	compare(125.0f);
	check(NativeAudioAssetSourceTestHook::fastLooseHits() == looseHits + 1,
		"unchanged loose file takes the native metadata path");
	const auto stamp = std::filesystem::last_write_time(path) + std::chrono::seconds(4);
	{
		std::fstream edit(path, std::ios::in | std::ios::out | std::ios::binary);
		edit.seekp(44);
		edit.put(90);
		check(edit.good());
	}
	std::filesystem::last_write_time(path, stamp);
	check(compare(125.0f) != original, "same-size sample rewrite takes effect immediately");
	writeWaveFile(path, 75U);
	std::filesystem::last_write_time(path, stamp);
	compare(75.0f);
	std::ofstream(path, std::ios::binary | std::ios::trunc) << "corrupt";
	std::unique_ptr<AudioPcmStream> stream;
	check(!fast.openPcmSampleStream(name, stream) && !reference.openPcmSampleStream(name, stream)
		&& archive.getReadCalls() == 1, "corrupt loose override still masks the archive");
	std::filesystem::remove(path);
	check(compare(350.0f) == initial && archive.getReadCalls() == 2, "deletion restores archive PCM");
	fast.invalidateSamplePcmCache();
	reference.invalidateSamplePcmCache();
	compare(350.0f);
	AudioPcmChunk old;
	check(archive.getReadCalls() == 3 && pinned->readPcm(old, 48000U) && old.data == initial,
		"explicit invalidation keeps existing streams alive");
	check(!fast.openPcmSampleStream(AsciiString("Data\\Audio\\..\\..\\main.wav"), stream),
		"fast lookup rejects paths escaping the configured root");

	// Creating symlinks may be unavailable without developer mode.
	std::filesystem::remove(sounds);
	const auto external = root / "Elsewhere";
	std::filesystem::create_directories(external);
	std::error_code error;
	std::filesystem::create_directory_symlink(external, sounds, error);
	if (!error) {
		writeWaveFile(external / "hit.wav", 75U);
		check(!fast.openPcmSampleStream(name, stream) && !stream,
			"replacing an absent directory with an escaping link revokes the cached hit");
		std::filesystem::remove(sounds);
	}
}
#endif
}

int runCatalogTest(int argc, char *argv[])
{
#if defined(RTS_NATIVE_AUDIO_HAS_FFMPEG_CLI)
	check(argc == 3 && std::string(argv[1]) == "--ffmpeg" && argv[2][0] != '\0',
		"FFmpeg-enabled catalog test receives the resolved fixture executable");
	const std::string ffmpegExecutable = argv[2];
#else
	(void)argc;
	(void)argv;
#endif
	AudioAssetCatalog catalog;
	Real duration = 0.0f;
	catalog.setDurationMS(AsciiString("attack.wav"), 100.0f);
	catalog.setDurationMS(AsciiString("main.wav"), 400.0f);
	catalog.setDurationMS(AsciiString("decay.wav"), 50.0f);
	check(catalog.getDurationMS(AsciiString("attack.wav"), duration) && duration == 100.0f,
		"injected attack duration is exact");
	check(catalog.getDurationMS(AsciiString("main.wav"), duration) && duration == 400.0f,
		"injected main duration is exact");
	check(catalog.getDurationMS(AsciiString("decay.wav"), duration) && duration == 50.0f,
		"injected decay duration is exact");
	AudioPcmChunk defaultPcm;
	check(catalog.decodePcm(AsciiString("main.wav"), defaultPcm, 3),
		"duration-only catalog entry produces bounded PCM");
	check(defaultPcm.frameCount == 3 && defaultPcm.data.size() == 3U * AudioAssetCatalog::BYTES_PER_FRAME,
		"duration-only PCM allocation is bounded before materialization");
	AudioPcmChunk continuation;
	check(catalog.decodePcmAt(AsciiString("main.wav"), continuation, 2, 100),
		"duration-only catalog entry supports deterministic continuation");
	check(continuation.frameCount == 2 && continuation.startSample == 100,
		"continuation preserves its nonzero source frame offset");
	check(catalog.getFileIdentity(AsciiString("main.wav")) != nullptr,
		"catalog exposes stable file identity for close notifications");

	catalog.setDurationMS(AsciiString("generals_attack.wav"), 125.0f);
	catalog.setDurationMS(AsciiString("generals_main.wav"), 350.0f);
	catalog.setDurationMS(AsciiString("generals_decay.wav"), 75.0f);
	catalog.setDurationMS(AsciiString("zerohour_attack.wav"), 10.0f);
	catalog.setDurationMS(AsciiString("zerohour_main.wav"), 20.0f);
	catalog.setDurationMS(AsciiString("zerohour_decay.wav"), 30.0f);

	check(catalog.getDurationMS(AsciiString("generals_attack.wav"), duration));
	check(duration == 125.0f);
	check(catalog.lookupDurationMS(AsciiString("generals_main.wav"), duration));
	check(duration == 350.0f);
	check(!catalog.getDurationMS(AsciiString("missing.wav"), duration));
	check(catalog.getEventDurationMS(AsciiString("generals_attack.wav"),
		AsciiString("generals_main.wav"), AsciiString("generals_decay.wav"), duration));
	check(duration == 550.0f);
	check(catalog.getEventDurationMS(AsciiString("zerohour_attack.wav"),
		AsciiString("zerohour_main.wav"), AsciiString("zerohour_decay.wav"), duration));
	check(duration == 60.0f);

	AudioPcmChunk pcm;
	check(catalog.decodePcm(AsciiString("generals_main.wav"), pcm, 4));
	check(pcm.sampleRate == AudioAssetCatalog::DEFAULT_SAMPLE_RATE);
	check(pcm.channels == AudioAssetCatalog::DEFAULT_CHANNELS);
	check(pcm.frameCount == 4);
	check(pcm.data.size() == 4U * AudioAssetCatalog::BYTES_PER_FRAME);

	AudioPcmChunk source;
	source.sampleRate = 22050;
	source.channels = 1;
	source.frameCount = 8;
	source.data.assign(8U * 2U, 0x7fU);
	check(!catalog.setPcm(AsciiString("voice.wav"), source, 12.0f),
		"catalog rejects non-shipping PCM instead of rewriting its format");
	source.sampleRate = AudioAssetCatalog::DEFAULT_SAMPLE_RATE;
	source.channels = AudioAssetCatalog::DEFAULT_CHANNELS;
	source.frameCount = 8;
	source.data.assign(8U * AudioAssetCatalog::BYTES_PER_FRAME, 0x7fU);
	source.format = AudioPcmFormat::SIGNED_16_INTERLEAVED_LITTLE_ENDIAN;
	check(catalog.setPcm(AsciiString("voice.wav"), source, 12.0f),
		"catalog accepts the bounded shipping PCM format");
	check(catalog.decodePcm(AsciiString("voice.wav"), pcm, 3));
	check(pcm.sampleRate == AudioAssetCatalog::DEFAULT_SAMPLE_RATE);
	check(pcm.channels == AudioAssetCatalog::DEFAULT_CHANNELS);
	check(pcm.frameCount == 3);
	check(pcm.data.size() == 3U * AudioAssetCatalog::BYTES_PER_FRAME);
	check(pcm.data[0] == 0x7fU);
	check(pcm.data[7] == 0x7fU);

	FixtureDirectory fixture(std::filesystem::temp_directory_path()
		/ ("rts-native-audio-real-source-" + std::to_string(_getpid())));
	const std::filesystem::path &root = fixture.path();
	std::filesystem::create_directories(root);
	const std::filesystem::path attackPath = root / "attack.wav";
	const std::filesystem::path mainPath = root / "main.wav";
	const std::filesystem::path decayPath = root / "decay.wav";
	writeWaveFile(attackPath, 125U);
	writeWaveFile(mainPath, 350U);
	writeWaveFile(decayPath, 75U);
	FileAudioAssetSource rootedSource(AsciiString((root / "Audio").string().c_str()));
	std::filesystem::create_directories(root / "Audio");
	writeWaveFile(root / "Audio" / "generated_attack.wav", 125U);
	check(rootedSource.getDurationMS(
		AsciiString("Audio\\generated_attack.wav"), duration)
		&& duration == 125.0f,
		"generated Audio root is not duplicated when resolving a virtual asset name");
	check(!rootedSource.getDurationMS(AsciiString("..\\main.wav"), duration),
		"configured audio root rejects parent traversal");
	check(!rootedSource.getDurationMS(AsciiString("Audio\\..\\main.wav"), duration),
		"configured audio root rejects traversal through its virtual prefix");
	check(!rootedSource.getDurationMS(AsciiString(mainPath.string().c_str()), duration),
		"configured audio root rejects absolute paths");
	const std::filesystem::path virtualPath = root / "virtual_main.wav";
	writeWaveFile(virtualPath, 350U);
	std::ifstream virtualInput(virtualPath, std::ios::binary | std::ios::ate);
	check(virtualInput.good(), "archive fixture opens for reading");
	const std::streamsize virtualSize = virtualInput.tellg();
	virtualInput.seekg(0, std::ios::beg);
	std::vector<std::uint8_t> virtualBytes(static_cast<std::size_t>(virtualSize));
	virtualInput.read(reinterpret_cast<char *>(virtualBytes.data()), virtualSize);
	check(virtualInput.good(), "archive fixture is fully read");
	virtualInput.close();
	MemoryVirtualAudioSource archiveSource("archive\\virtual_main.wav", std::move(virtualBytes));
	FileAudioAssetSource archiveAwareSource(AsciiString(root.string().c_str()), &archiveSource);
	check(archiveAwareSource.getDurationMS(AsciiString("archive\\virtual_main.wav"), duration)
		&& duration == 350.0f,
		"archive-backed audio is resolved when no loose file exists");
	AudioPcmChunk archiveChunk;
	check(archiveAwareSource.decodePcmAt(AsciiString("archive\\virtual_main.wav"),
		archiveChunk, 3U, 7U)
		&& archiveChunk.frameCount == 3U && archiveChunk.startSample == 7,
		"archive-backed audio decodes a bounded continuation");
	const UnsignedInt fallbackReadsBeforeIdentity = archiveSource.getReadCalls();
	check(archiveAwareSource.getFileIdentity(AsciiString("archive\\virtual_main.wav")) != nullptr
		&& archiveSource.getReadCalls() == fallbackReadsBeforeIdentity,
		"archive fallback exposes cached identity without another provider read");
	check(archiveAwareSource.matchesFileIdentity(
		AsciiString("archive\\virtual_main.wav"), &archiveSource),
		"archive source bridges a legacy caller identity through its provider");
	FileAudioAssetSource realSource;
	check(realSource.getDurationMS(AsciiString(attackPath.string().c_str()), duration)
		&& duration == 125.0f, "filesystem source reports exact Generals attack duration");
	check(realSource.getDurationMS(AsciiString(mainPath.string().c_str()), duration)
		&& duration == 350.0f, "filesystem source reports exact Generals main duration");
	check(realSource.getDurationMS(AsciiString(decayPath.string().c_str()), duration)
		&& duration == 75.0f, "filesystem source reports exact Generals decay duration");
	Real generalsDuration = 0.0f;
	check(realSource.getEventDurationMS(
		AsciiString(attackPath.string().c_str()),
		AsciiString(mainPath.string().c_str()),
		AsciiString(decayPath.string().c_str()), generalsDuration)
		&& generalsDuration == 550.0f, "filesystem source sums Generals script duration");

	const std::filesystem::path zhAttackPath = root / "zh_attack.wav";
	const std::filesystem::path zhMainPath = root / "zh_main.wav";
	const std::filesystem::path zhDecayPath = root / "zh_decay.wav";
	writeWaveFile(zhAttackPath, 10U);
	writeWaveFile(zhMainPath, 20U);
	writeWaveFile(zhDecayPath, 30U);
	Real zhDuration = 0.0f;
	check(realSource.getEventDurationMS(
		AsciiString(zhAttackPath.string().c_str()),
		AsciiString(zhMainPath.string().c_str()),
		AsciiString(zhDecayPath.string().c_str()), zhDuration)
		&& zhDuration == 60.0f, "filesystem source sums Zero Hour script duration");

	AudioPcmChunk realChunk;
	check(realSource.decodePcmAt(AsciiString(mainPath.string().c_str()), realChunk, 3U, 7U),
		"filesystem source decodes bounded PCM continuation");
	check(realChunk.sampleRate == 48000U && realChunk.channels == 2U
		&& realChunk.frameCount == 3U && realChunk.startSample == 7,
		"filesystem PCM preserves output format and continuation offset");
	check(realChunk.data.size() == 3U * 2U * sizeof(Short),
		"filesystem PCM allocation is bounded to requested frames");
	check(realSource.getFileIdentity(AsciiString(mainPath.string().c_str())) != nullptr,
		"filesystem source exposes stable file identity");
	check(!realSource.getDurationMS(AsciiString((root / "missing.wav").string().c_str()), duration),
		"filesystem source safely rejects missing assets");
	const std::filesystem::path corruptPath = root / "corrupt.wav";
	std::ofstream corrupt(corruptPath, std::ios::binary | std::ios::trunc);
	corrupt.write("not-a-wave", 10);
	corrupt.close();
	check(!realSource.getDurationMS(AsciiString(corruptPath.string().c_str()), duration),
		"filesystem source safely rejects corrupt assets");

#if defined(RTS_NATIVE_AUDIO_HAS_FFMPEG_CLI)
#if defined(_WIN64) && defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
	checkLiveSampleOverrides(root);
	checkMissingAudioRoot(root);
	checkSampleBlocks(root);
	{
		SampleRecycleOption option;
		const auto recycled = root / "recycled";
		std::filesystem::create_directories(recycled);
		writeWaveFile(recycled / "main.wav", 350U);
		checkMissingAudioRoot(recycled, true);
	}
#endif
	const std::filesystem::path monoPath = root / "mono.wav";
	writeWaveFrames(monoPath, 512U, 48000U, 1U);
	AudioPcmChunk monoReference;
	check(realSource.decodePcmAt(AsciiString(monoPath.string().c_str()), monoReference, 512U, 0U)
		&& monoReference.sourceChannels == 1U && monoReference.frameCount == 512U,
		"mono PCM fallback exposes the original channel provenance");
	std::unique_ptr<AudioPcmStream> monoStream;
	AudioPcmChunk monoStreamChunk;
	check(realSource.openPcmStream(AsciiString(monoPath.string().c_str()), monoStream)
		&& monoStream->readPcm(monoStreamChunk, 512U)
		&& monoStreamChunk.sourceChannels == 1U && monoStreamChunk.data == monoReference.data,
		"legacy asset streams duplicate mono at unity like the PCM fallback");
	monoStream.reset();
	MemoryVirtualAudioSource monoArchive("archive\\mono.wav", readBinaryFile(monoPath));
	FileAudioAssetSource monoSource(AsciiString(root.string().c_str()), &monoArchive);
	monoSource.setSamplePcmCacheBudget(4096U);
	for (int playback = 0; playback < 2; ++playback) {
		check(monoSource.openPcmSampleStream(AsciiString("archive\\mono.wav"), monoStream)
			&& monoStream->readPcm(monoStreamChunk, 512U)
			&& monoStreamChunk.sourceChannels == 1U && monoStreamChunk.data == monoReference.data,
			"archive and cached mono samples retain unity duplication and provenance");
		monoStream.reset();
	}
	check(monoArchive.getReadCalls() == 1U, "mono sample gain is preserved on a real cache hit");
	const std::filesystem::path monoGenericPath = root / "mono.aiff";
	check(runFFmpeg(ffmpegExecutable, monoPath, "pcm_s16le", monoGenericPath) == 0,
		"FFmpeg creates the lossless mono generic-container fixture");
	check(realSource.decodePcmAt(AsciiString(monoGenericPath.string().c_str()), monoStreamChunk, 512U, 0U)
		&& monoStreamChunk.sourceChannels == 1U && monoStreamChunk.data == monoReference.data,
		"loose FFmpeg range decoding matches unity mono PCM fallback levels");
	MemoryVirtualAudioSource monoGenericArchive("archive\\mono.aiff", readBinaryFile(monoGenericPath));
	FileAudioAssetSource monoGenericSource(AsciiString(root.string().c_str()), &monoGenericArchive);
	check(monoGenericSource.decodePcmAt(AsciiString("archive\\mono.aiff"), monoStreamChunk, 512U, 0U)
		&& monoStreamChunk.sourceChannels == 1U && monoStreamChunk.data == monoReference.data,
		"archive FFmpeg range decoding matches unity mono PCM fallback levels");

	const std::filesystem::path adpcmPath = root / "adpcm.wav";
	check(runFFmpeg(ffmpegExecutable, mainPath, "adpcm_ima_wav", adpcmPath) == 0,
		"FFmpeg creates a deterministic IMA ADPCM fixture");
#if defined(_WIN64) && defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
	checkPcmProbeLimit(root, adpcmPath);
#endif
	MemoryVirtualAudioSource adpcmArchive("archive\\adpcm.wav", readBinaryFile(adpcmPath));
	FileAudioAssetSource adpcmSource(AsciiString(root.string().c_str()), &adpcmArchive);
	check(adpcmSource.getDurationMS(AsciiString("archive\\adpcm.wav"), duration)
		&& duration == 350.0f, "archive ADPCM duration remains exact");
	AudioPcmChunk adpcmChunk;
	check(adpcmSource.decodePcmAt(AsciiString("archive\\adpcm.wav"), adpcmChunk, 3U, 7U),
		"archive ADPCM decodes through the audio-only FFmpeg provider path");
	check(adpcmChunk.sampleRate == 48000U && adpcmChunk.channels == 2U
		&& adpcmChunk.frameCount == 3U && adpcmChunk.startSample == 7
		&& adpcmChunk.data.size() == 3U * 2U * sizeof(Short),
		"archive ADPCM PCM remains bounded 48 kHz stereo s16");

	MemoryVirtualAudioSource cachedArchive("archive\\cached.wav", readBinaryFile(mainPath));
	cachedArchive.setAlias("archive\\cache-alias.wav");
	FileAudioAssetSource cachedSource(AsciiString(root.string().c_str()), &cachedArchive);
	const AsciiString cachedName("archive\\cached.wav");
	const AsciiString aliasName("archive\\cache-alias.wav");
	std::unique_ptr<AudioPcmStream> cachedFirst;
	std::unique_ptr<AudioPcmStream> cachedSecond;
	check(cachedSource.openPcmSampleStream(cachedName, cachedFirst)
		&& cachedSource.openPcmSampleStream(cachedName, cachedSecond)
		&& cachedArchive.getReadCalls() == 2U,
		"short sample caching is disabled unless its owner opts in");
	cachedFirst.reset();
	cachedSecond.reset();
	constexpr std::size_t shortSampleBytes = 350U * 48U * 4U;
	cachedSource.setSamplePcmCacheBudget(shortSampleBytes);
	const UnsignedInt readsBeforeCache = cachedArchive.getReadCalls();
	check(cachedSource.openPcmSampleStream(cachedName, cachedFirst)
		&& cachedSource.openPcmSampleStream(cachedName, cachedSecond)
		&& cachedArchive.getReadCalls() == readsBeforeCache + 1U,
		"short sample playback reuses decoded PCM without another archive read");
	AudioPcmChunk cachedFirstChunk;
	AudioPcmChunk cachedSecondChunk;
	check(cachedFirst->readPcm(cachedFirstChunk, 7U)
		&& cachedSecond->readPcm(cachedSecondChunk, 7U)
		&& cachedFirstChunk.data == cachedSecondChunk.data
		&& cachedFirstChunk.startSample == 0 && cachedSecondChunk.startSample == 0,
		"cached playbacks have independent cursors and identical source samples");
	check(cachedFirst->readPcm(cachedFirstChunk, 7U) && cachedFirstChunk.startSample == 7,
		"one cached playback advances without changing another playback");
	std::unique_ptr<AudioPcmStream> uncachedSpeech;
	check(cachedSource.openPcmStream(cachedName, uncachedSpeech)
		&& cachedArchive.getReadCalls() == readsBeforeCache + 2U,
		"the music and speech stream entrypoint bypasses the sample cache");
	uncachedSpeech.reset();
	cachedSource.invalidateSamplePcmCache();
	const UnsignedInt readsBeforePinned = cachedArchive.getReadCalls();
	std::unique_ptr<AudioPcmStream> pinnedFallback;
	check(cachedSource.openPcmSampleStream(aliasName, pinnedFallback),
		"an old-generation pinned sample does not block uncached playback");
	pinnedFallback.reset();
	check(cachedSource.openPcmSampleStream(aliasName, pinnedFallback)
		&& cachedArchive.getReadCalls() == readsBeforePinned + 2U,
		"invalidated but live PCM keeps its budget charge and cannot grow the cache");
	pinnedFallback.reset();
	check(cachedSecond->readPcm(cachedSecondChunk, 7U) && cachedSecondChunk.startSample == 7,
		"invalidation leaves an active immutable sample and cursor valid");
	cachedFirst.reset();
	cachedSecond.reset();
	const UnsignedInt readsAfterUnpin = cachedArchive.getReadCalls();
	check(cachedSource.openPcmSampleStream(aliasName, cachedFirst),
		"released pinned PCM returns its byte budget");
	cachedFirst.reset();
	check(cachedSource.openPcmSampleStream(aliasName, cachedFirst)
		&& cachedArchive.getReadCalls() == readsAfterUnpin + 1U,
		"a newly available budget caches the replacement sample");
	cachedFirst.reset();
	const UnsignedInt readsBeforeEviction = cachedArchive.getReadCalls();
	check(cachedSource.openPcmSampleStream(cachedName, cachedFirst),
		"an unpinned least-recent sample can be evicted for a new sound");
	cachedFirst.reset();
	check(cachedSource.openPcmSampleStream(aliasName, cachedFirst)
		&& cachedArchive.getReadCalls() == readsBeforeEviction + 2U,
		"evicted entries are decoded again instead of exceeding the one-sample budget");
	cachedFirst.reset();
	MemoryVirtualAudioSource replacementArchive("archive\\cached.wav", readBinaryFile(decayPath));
	cachedSource.setVirtualFileSource(&replacementArchive);
	check(cachedSource.openPcmSampleStream(cachedName, cachedFirst)
		&& cachedFirst->durationMS() == 75.0f && replacementArchive.getReadCalls() == 1U,
		"replacing the virtual source invalidates cached PCM from the previous generation");
	cachedFirst.reset();
	cachedSource.setSamplePcmCacheBudget(0);
	check(cachedSource.openPcmSampleStream(cachedName, cachedFirst)
		&& cachedSource.openPcmSampleStream(cachedName, cachedSecond)
		&& replacementArchive.getReadCalls() == 3U,
		"disabling the cache releases reusable entries and restores sequential playback");
	cachedFirst.reset();
	cachedSecond.reset();

	FileAudioAssetSource looseCachedSource;
	looseCachedSource.setSamplePcmCacheBudget(192000U);
	const std::filesystem::path looseCachedPath = root / "cached_loose.wav";
	writeWaveFile(looseCachedPath, 125U);
	const AsciiString looseCachedName(looseCachedPath.string().c_str());
	check(looseCachedSource.openPcmSampleStream(looseCachedName, cachedFirst)
		&& cachedFirst->durationMS() == 125.0f, "a loose short sample is cacheable");
	writeWaveFile(looseCachedPath, 75U);
	check(looseCachedSource.openPcmSampleStream(looseCachedName, cachedSecond)
		&& cachedSecond->durationMS() == 75.0f && cachedFirst->durationMS() == 125.0f,
		"loose file metadata invalidates a changed asset without mutating active PCM");
	cachedFirst.reset();
	cachedSecond.reset();
	MemoryVirtualAudioSource overrideArchive("archive\\override.wav", readBinaryFile(mainPath));
	FileAudioAssetSource overrideSource(AsciiString(root.string().c_str()), &overrideArchive);
	overrideSource.setSamplePcmCacheBudget(192000U);
	const AsciiString overrideName("archive\\override.wav");
	check(overrideSource.openPcmSampleStream(overrideName, cachedFirst)
		&& cachedFirst->durationMS() == 350.0f && overrideArchive.getReadCalls() == 1U,
		"archive PCM is cached before a matching loose override exists");
	std::filesystem::create_directories(root / "archive");
	writeWaveFile(root / "archive" / "override.wav", 75U);
	check(overrideSource.openPcmSampleStream(overrideName, cachedSecond)
		&& cachedSecond->durationMS() == 75.0f && cachedFirst->durationMS() == 350.0f
		&& overrideArchive.getReadCalls() == 1U,
		"new loose overrides invalidate virtual cache hits while active archive PCM stays immutable");
	cachedFirst.reset();
	cachedSecond.reset();
	const std::filesystem::path twoSecondPath = root / "two-second.wav";
	writeWaveFile(twoSecondPath, 2000U);
	MemoryVirtualAudioSource twoSecondArchive("archive\\two-second.wav",
		readBinaryFile(twoSecondPath));
	twoSecondArchive.setAlias("archive\\two-second-alias.wav");
	FileAudioAssetSource twoSecondSource(AsciiString(root.string().c_str()), &twoSecondArchive);
	const AsciiString twoSecondName("archive\\two-second.wav");
	const AsciiString twoSecondAlias("archive\\two-second-alias.wav");
	constexpr std::size_t twoSecondPcmBytes = 2000U * 48U * 4U;
	twoSecondSource.setSamplePcmCacheBudget(twoSecondPcmBytes);
	check(twoSecondSource.openPcmSampleStream(twoSecondName, cachedFirst)
		&& twoSecondSource.openPcmSampleStream(twoSecondName, cachedSecond)
		&& twoSecondArchive.getReadCalls() == 1U,
		"two-second sample reuses one bounded PCM cache entry across concurrent voices");
	AudioPcmChunk firstSecond, secondSecond;
	check(cachedFirst->readPcm(firstSecond, 48000U)
		&& cachedSecond->readPcm(secondSecond, 48000U)
		&& firstSecond.data == secondSecond.data
		&& firstSecond.startSample == 0 && secondSecond.startSample == 0,
		"concurrent two-second voices have independent matching first chunks");
	check(cachedFirst->readPcm(firstSecond, 48000U)
		&& firstSecond.startSample == 48000 && !cachedSecond->isEnded()
		&& cachedSecond->readPcm(secondSecond, 48000U)
		&& secondSecond.startSample == 48000 && firstSecond.data == secondSecond.data
		&& cachedFirst->isEnded() && cachedSecond->isEnded(),
		"both cached voices preserve complete second chunks and independent cursors");
	cachedFirst.reset();
	cachedSecond.reset();
	check(twoSecondSource.openPcmSampleStream(twoSecondAlias, cachedFirst)
		&& twoSecondSource.openPcmSampleStream(twoSecondName, cachedSecond)
		&& twoSecondArchive.getReadCalls() == 3U,
		"a one-sample budget evicts unpinned two-second PCM without exceeding its cap");
	cachedFirst.reset();
	cachedSecond.reset();
	twoSecondSource.setSamplePcmCacheBudget(twoSecondPcmBytes - 1U);
	const UnsignedInt readsBeforeBudgetRefusal = twoSecondArchive.getReadCalls();
	check(twoSecondSource.openPcmSampleStream(twoSecondName, cachedFirst)
		&& twoSecondSource.openPcmSampleStream(twoSecondName, cachedSecond)
		&& twoSecondArchive.getReadCalls() == readsBeforeBudgetRefusal + 2U,
		"a two-second sample larger than the byte budget remains uncached");
	cachedFirst.reset();
	cachedSecond.reset();
	twoSecondSource.setSamplePcmCacheBudget(twoSecondPcmBytes);
	check(twoSecondSource.openPcmSampleStream(twoSecondName, cachedFirst),
		"two-second PCM can be pinned by an active voice before source replacement");
	const std::filesystem::path replacementPath = root / "replacement-second.wav";
	writeWaveFile(replacementPath, 1500U);
	MemoryVirtualAudioSource twoSecondReplacement("archive\\two-second.wav",
		readBinaryFile(replacementPath));
	twoSecondSource.setVirtualFileSource(&twoSecondReplacement);
	check(twoSecondSource.openPcmSampleStream(twoSecondName, cachedSecond)
		&& cachedFirst->durationMS() == 2000.0f
		&& cachedSecond->durationMS() == 1500.0f
		&& twoSecondReplacement.getReadCalls() == 1U,
		"source mutation leaves active two-second PCM immutable and opens new bytes");
	cachedSecond.reset();
	check(twoSecondSource.openPcmSampleStream(twoSecondName, cachedSecond)
		&& twoSecondReplacement.getReadCalls() == 2U,
		"pinned old PCM retains its charge so the replacement stays uncached");
	cachedFirst.reset();
	cachedSecond.reset();
	const std::filesystem::path threeSecondPath = root / "three-second.wav";
	writeWaveFile(threeSecondPath, 3000U);
	MemoryVirtualAudioSource threeSecondArchive("archive\\three-second.wav",
		readBinaryFile(threeSecondPath));
	FileAudioAssetSource threeSecondSource(AsciiString(root.string().c_str()), &threeSecondArchive);
	threeSecondSource.setSamplePcmCacheBudget(4194304U);
	const AsciiString threeSecondName("archive\\three-second.wav");
	check(threeSecondSource.openPcmSampleStream(threeSecondName, cachedFirst)
		&& threeSecondSource.openPcmSampleStream(threeSecondName, cachedSecond)
		&& threeSecondArchive.getReadCalls() == 1U
		&& cachedFirst->durationMS() == 3000.0f,
		"three-second cap admits complete multi-chunk PCM within the installed byte budget");
	for (UnsignedInt second = 0; second < 3U; ++second) {
		AudioPcmChunk chunk;
		check(cachedFirst->readPcm(chunk, 48000U)
			&& chunk.frameCount == 48000U && chunk.startSample == second * 48000U,
			"three-second cached playback retains every ordered output chunk");
	}
	check(cachedFirst->isEnded() && cachedSecond->durationMS() == 3000.0f,
		"three-second cached playback ends only after the full source duration");
	cachedFirst.reset();
	cachedSecond.reset();
#if defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
	cachedSource.setVirtualFileSource(&cachedArchive);
	cachedSource.setSamplePcmCacheBudget(192000U);
	NativeAudioAssetSourceTestHook::failFFmpegReadFrameAfter(1U);
	check(cachedSource.openPcmSampleStream(cachedName, cachedFirst),
		"a failed cache fill falls back to a fresh ordinary decoder");
	AudioPcmChunk failedCacheChunk;
	check(!cachedFirst->readPcm(failedCacheChunk, 48000U) && !cachedFirst->isEnded(),
		"a cache-fill decode failure is not published as truncated PCM or clean EOF");
	NativeAudioAssetSourceTestHook::clearFFmpegReadFrameFailure();
	cachedFirst.reset();
	const UnsignedInt readsAfterCacheFailure = cachedArchive.getReadCalls();
	check(cachedSource.openPcmSampleStream(cachedName, cachedFirst)
		&& cachedSource.openPcmSampleStream(cachedName, cachedSecond)
		&& cachedArchive.getReadCalls() == readsAfterCacheFailure + 1U,
		"a failed cache fill does not poison subsequent complete sample reuse");
	cachedFirst.reset();
	cachedSecond.reset();
#endif

#if defined(_WIN64)
	BudgetVirtualAudioSource nativeBudgetArchive(readBinaryFile(twoSecondPath));
	FileAudioAssetSource nativeBudgetSource(AsciiString(root.string().c_str()), &nativeBudgetArchive);
	nativeBudgetSource.setSamplePcmCacheBudget(8U * 1024U * 1024U);
	for (UnsignedInt index = 0; index < 11U; ++index) {
		const std::string name = "archive\\budget-" + std::to_string(index) + ".wav";
		check(nativeBudgetSource.openPcmSampleStream(AsciiString(name.c_str()), cachedFirst),
			"native default budget opens each two-second sample");
		cachedFirst.reset();
	}
	check(nativeBudgetSource.openPcmSampleStream(AsciiString("archive\\budget-0.wav"), cachedFirst)
		&& nativeBudgetArchive.getReadCalls() == 11U,
		"explicit 8 MiB budget retains eleven two-second samples beyond 4 MiB");
	cachedFirst.reset();
	for (UnsignedInt index = 11U; index < 22U; ++index) {
		const std::string name = "archive\\budget-" + std::to_string(index) + ".wav";
		check(nativeBudgetSource.openPcmSampleStream(AsciiString(name.c_str()), cachedFirst),
			"native cache admits later samples within its bounded LRU");
		cachedFirst.reset();
	}
	check(nativeBudgetSource.openPcmSampleStream(AsciiString("archive\\budget-1.wav"), cachedFirst)
		&& nativeBudgetArchive.getReadCalls() == 23U,
		"native 8 MiB cache evicts its oldest unpinned sample at the byte bound");
	cachedFirst.reset();
	BudgetVirtualAudioSource exactFourArchive(readBinaryFile(twoSecondPath));
	FileAudioAssetSource exactFourSource(AsciiString(root.string().c_str()), &exactFourArchive);
	exactFourSource.setSamplePcmCacheBudget(4U * 1024U * 1024U);
	for (UnsignedInt index = 0; index < 11U; ++index) {
		const std::string name = "archive\\budget-" + std::to_string(index) + ".wav";
		check(exactFourSource.openPcmSampleStream(AsciiString(name.c_str()), cachedFirst),
			"exact 4 MiB cache opens each two-second sample");
		cachedFirst.reset();
	}
	check(exactFourSource.openPcmSampleStream(AsciiString("archive\\budget-0.wav"), cachedFirst)
		&& exactFourArchive.getReadCalls() == 12U,
		"direct 4 MiB setter evicts instead of silently growing to 8 MiB");
	cachedFirst.reset();
	BudgetVirtualAudioSource customBudgetArchive(readBinaryFile(twoSecondPath));
	FileAudioAssetSource customBudgetSource(AsciiString(root.string().c_str()), &customBudgetArchive);
	customBudgetSource.setSamplePcmCacheBudget(0);
	check(customBudgetSource.openPcmSampleStream(AsciiString("archive\\budget-0.wav"), cachedFirst)
		&& customBudgetSource.openPcmSampleStream(AsciiString("archive\\budget-0.wav"), cachedSecond)
		&& customBudgetArchive.getReadCalls() == 2U,
		"zero budget still disables native sample caching");
	cachedFirst.reset();
	cachedSecond.reset();
	customBudgetSource.setSamplePcmCacheBudget(twoSecondPcmBytes);
	check(customBudgetSource.openPcmSampleStream(AsciiString("archive\\budget-0.wav"), cachedFirst),
		"custom one-entry budget admits its first sample");
	cachedFirst.reset();
	check(customBudgetSource.openPcmSampleStream(AsciiString("archive\\budget-1.wav"), cachedFirst),
		"custom one-entry budget evicts for its second sample");
	cachedFirst.reset();
	check(customBudgetSource.openPcmSampleStream(AsciiString("archive\\budget-0.wav"), cachedFirst)
		&& customBudgetArchive.getReadCalls() == 5U,
		"native default promotion does not override smaller custom byte budgets");
	cachedFirst.reset();
#endif

	const std::filesystem::path genericPath = root / "main.aiff";
	check(runFFmpeg(ffmpegExecutable, mainPath, "pcm_s16le", genericPath) == 0,
		"FFmpeg creates a deterministic non-WAVE audio container");
	check(realSource.getDurationMS(AsciiString(genericPath.string().c_str()), duration)
		&& duration == 350.0f, "FFmpeg source reports exact generic audio duration");
	AudioPcmChunk genericChunk;
	check(realSource.decodePcmAt(AsciiString(genericPath.string().c_str()), genericChunk, 3U, 7U),
		"FFmpeg source decodes generic audio without a video stream");
	check(genericChunk.sampleRate == 48000U && genericChunk.channels == 2U
		&& genericChunk.frameCount == 3U && genericChunk.data.size() == 3U * 2U * sizeof(Short),
		"FFmpeg generic PCM remains bounded 48 kHz stereo s16");

	constexpr UnsignedInt exactSourceFrames = 220523U;
	constexpr UnsignedInt exactSourceRate = 44100U;
	const std::filesystem::path exactDurationPath = root / "exact_duration.wav";
	writeWaveFrames(exactDurationPath, exactSourceFrames, exactSourceRate);
	std::unique_ptr<AudioPcmStream> exactDurationStream;
	check(realSource.openPcmStream(AsciiString(exactDurationPath.string().c_str()),
		exactDurationStream) && exactDurationStream != nullptr,
		"filesystem source opens a non-millisecond persistent stream");
	const std::uint64_t estimatedExactFrames =
		(static_cast<std::uint64_t>(exactSourceFrames) * 48000U + exactSourceRate / 2U)
		/ exactSourceRate;
	check(exactDurationStream->durationMS() > 5000.0f
		&& exactDurationStream->durationMS() < 5001.0f,
		"persistent stream preserves sub-millisecond duration metadata");
	const std::uint64_t drainedExactFrames = consumePcmStream(*exactDurationStream);
	check(drainedExactFrames >= estimatedExactFrames
		&& drainedExactFrames <= estimatedExactFrames + 1U,
		"non-millisecond persistent stream drains through decoder EOF");

	const std::filesystem::path longPath = root / "long.wav";
	const std::filesystem::path longAdpcmPath = root / "long_adpcm.wav";
	writeWaveFile(longPath, 5000U);
	MemoryVirtualAudioSource ambientArchive("archive\\ambient.wav", readBinaryFile(longPath));
	FileAudioAssetSource ambientSource(AsciiString(root.string().c_str()), &ambientArchive);
	ambientSource.setSamplePcmCacheBudget(1920000U);
	check(ambientSource.openPcmSampleStream(AsciiString("archive\\ambient.wav"), cachedFirst)
		&& ambientSource.openPcmSampleStream(AsciiString("archive\\ambient.wav"), cachedSecond)
		&& ambientArchive.getReadCalls() == 1U,
		"five-second ambience reuses complete decoded PCM across concurrent voices");
	AudioPcmChunk ambientFirst, ambientSecond;
	for (UnsignedInt second = 0; second < 5U; ++second) {
		check(cachedFirst->readPcm(ambientFirst, 48000U)
			&& cachedSecond->readPcm(ambientSecond, 48000U)
			&& ambientFirst.startSample == second * 48000U
			&& ambientFirst.data == ambientSecond.data,
			"cached ambience keeps independent cursors and identical PCM");
	}
	check(cachedFirst->isEnded() && cachedSecond->isEnded(),
		"cached ambience ends after its full five-second duration");
	cachedFirst.reset();
	cachedSecond.reset();
	const std::filesystem::path exactCacheLimitPath = root / "exact-cache-limit.wav";
	writeWaveFile(exactCacheLimitPath, 8000U);
	MemoryVirtualAudioSource exactCacheLimitArchive("archive\\exact-cache-limit.wav",
		readBinaryFile(exactCacheLimitPath));
	FileAudioAssetSource exactCacheLimitSource(AsciiString(root.string().c_str()),
		&exactCacheLimitArchive);
	exactCacheLimitSource.setSamplePcmCacheBudget(8U * 1024U * 1024U);
	check(exactCacheLimitSource.openPcmSampleStream(
		AsciiString("archive\\exact-cache-limit.wav"), cachedFirst)
		&& exactCacheLimitSource.openPcmSampleStream(
			AsciiString("archive\\exact-cache-limit.wav"), cachedSecond)
		&& exactCacheLimitArchive.getReadCalls() == 1U
		&& cachedFirst->durationMS() == 8000.0f && cachedSecond->durationMS() == 8000.0f,
		"an eight-second sample at the duration limit is cached and shared");
	for (UnsignedInt second = 0; second < 8U; ++second) {
		check(cachedFirst->readPcm(ambientFirst, 48000U)
			&& cachedSecond->readPcm(ambientSecond, 48000U)
			&& ambientFirst.startSample == second * 48000U
			&& ambientFirst.data == ambientSecond.data,
			"cached eight-second boundary streams preserve every matching PCM chunk");
	}
	check(cachedFirst->isEnded() && cachedSecond->isEnded(),
		"cached eight-second boundary streams end after all eight chunks");
	cachedFirst.reset();
	cachedSecond.reset();
	const std::filesystem::path justOverCacheLimitPath = root / "just-over-cache-limit.wav";
	writeWaveFile(justOverCacheLimitPath, 8001U);
	MemoryVirtualAudioSource justOverCacheLimitArchive("archive\\just-over-cache-limit.wav",
		readBinaryFile(justOverCacheLimitPath));
	FileAudioAssetSource justOverCacheLimitSource(AsciiString(root.string().c_str()),
		&justOverCacheLimitArchive);
	justOverCacheLimitSource.setSamplePcmCacheBudget(8U * 1024U * 1024U);
	check(justOverCacheLimitSource.openPcmSampleStream(
		AsciiString("archive\\just-over-cache-limit.wav"), cachedFirst)
		&& justOverCacheLimitSource.openPcmSampleStream(
			AsciiString("archive\\just-over-cache-limit.wav"), cachedSecond)
		&& justOverCacheLimitArchive.getReadCalls() == 2U
		&& cachedFirst->durationMS() > 8000.0f && cachedSecond->durationMS() > 8000.0f,
		"a sample one millisecond above the duration limit remains an uncached stream");
	cachedFirst.reset();
	cachedSecond.reset();
	const std::filesystem::path overLimitPath = root / "over-limit.wav";
	writeWaveFile(overLimitPath, 9000U);
	MemoryVirtualAudioSource overLimitArchive("archive\\over-limit.wav",
		readBinaryFile(overLimitPath));
	FileAudioAssetSource overLimitSource(AsciiString(root.string().c_str()), &overLimitArchive);
	overLimitSource.setSamplePcmCacheBudget(8U * 1024U * 1024U);
	check(overLimitSource.openPcmSampleStream(AsciiString("archive\\over-limit.wav"), cachedFirst)
		&& overLimitSource.openPcmSampleStream(AsciiString("archive\\over-limit.wav"), cachedSecond)
		&& overLimitArchive.getReadCalls() == 2U,
		"sound effects above the eight-second cap remain sequential streams");
	cachedFirst.reset();
	cachedSecond.reset();
	check(runFFmpeg(ffmpegExecutable, longPath, "adpcm_ima_wav", longAdpcmPath) == 0,
		"FFmpeg creates the persistent-stream ADPCM fixture");
	checkTransferredStream(root, longPath, true);
	checkTransferredStream(root, longAdpcmPath, false);
#if defined(_M_X64) && !defined(_M_ARM64EC) && defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
	checkTransferredStream(root, longPath, true, true);
	checkTransferredStream(root, longAdpcmPath, false, true);
	checkPrimeAdmission(root, longPath);
#endif
	std::unique_ptr<AudioPcmStream> looseStream;
	check(realSource.openPcmStream(
		AsciiString(longAdpcmPath.string().c_str()), looseStream) && looseStream != nullptr,
		"filesystem source opens a persistent FFmpeg PCM stream");
	check(looseStream->sampleRate() == 48000U && looseStream->durationMS() > 4900.0f
		&& looseStream->durationMS() < 5100.0f,
		"persistent filesystem stream exposes bounded output metadata");
#if defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
	NativeAudioAssetSourceTestHook::failFFmpegReadFrameAfter(1U);
	AudioPcmChunk streamReadFailureChunk;
	check(!looseStream->readPcm(streamReadFailureChunk, 48000U)
		&& streamReadFailureChunk.frameCount == 0U
		&& streamReadFailureChunk.data.empty(),
		"persistent FFmpeg stream rejects non-EOF read errors without returning partial PCM");
	NativeAudioAssetSourceTestHook::clearFFmpegReadFrameFailure();
	looseStream.reset();
	check(realSource.openPcmStream(
		AsciiString(longAdpcmPath.string().c_str()), looseStream) && looseStream != nullptr,
		"persistent FFmpeg stream can be reopened after a terminal read failure");
#endif
	const std::uint64_t looseFrames = consumePcmStream(*looseStream);
	check(looseFrames >= 4U * 48000U && looseFrames <= 6U * 48000U,
		"persistent filesystem stream drains the complete fixture");

	MemoryVirtualAudioSource longArchive("archive\\long_adpcm.wav", readBinaryFile(longAdpcmPath));
	FileAudioAssetSource longArchiveSource(AsciiString(root.string().c_str()), &longArchive);
	std::unique_ptr<AudioPcmStream> archiveStream;
	check(longArchiveSource.openPcmStream(AsciiString("archive\\long_adpcm.wav"), archiveStream)
		&& archiveStream != nullptr, "archive source opens a persistent FFmpeg PCM stream");
	check(longArchive.getReadCalls() == 1U,
		"archive-backed persistent stream reads its virtual asset exactly once");
	const void *archiveIdentity = longArchiveSource.getFileIdentity(
		AsciiString("archive\\long_adpcm.wav"));
	check(archiveIdentity != nullptr && longArchive.getReadCalls() == 1U
		&& longArchiveSource.matchesFileIdentity(
			AsciiString("archive\\long_adpcm.wav"), archiveIdentity)
		&& longArchive.getReadCalls() == 1U,
		"stream-cached archive identity matches without rereading the asset");
#if defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
	NativeAudioAssetSourceTestHook::failFFmpegReadFrameAfter(1U);
	AudioPcmChunk boundedReadFailureChunk;
	check(!longArchiveSource.decodePcmAt(AsciiString("archive\\long_adpcm.wav"),
		boundedReadFailureChunk, 48000U, 0U)
		&& boundedReadFailureChunk.frameCount == 0U
		&& boundedReadFailureChunk.data.empty(),
		"bounded FFmpeg fallback rejects non-EOF read errors without returning partial PCM");
	NativeAudioAssetSourceTestHook::clearFFmpegReadFrameFailure();
#endif
	const std::uint64_t archiveFrames = consumePcmStream(*archiveStream);
	check(archiveFrames >= 4U * 48000U && archiveFrames <= 6U * 48000U,
		"persistent archive stream drains the complete fixture");
	// Release decoder/file handles before removing the temporary fixture tree.
	archiveStream.reset();
	looseStream.reset();

#endif
	return 0;
}

int main(int argc, char *argv[])
{
#if defined(_MSC_VER)
	// Keep unexpected CRT failures in the CTest log instead of opening an
	// interactive Visual C++ Runtime or Windows Error Reporting dialog.
	_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
	try {
		return runCatalogTest(argc, argv);
	} catch (const TestFailure &) {
		return EXIT_FAILURE;
	} catch (const std::exception &error) {
		std::fprintf(stderr, "FAIL: catalog test exception: %s\n", error.what());
		return EXIT_FAILURE;
	}
}
