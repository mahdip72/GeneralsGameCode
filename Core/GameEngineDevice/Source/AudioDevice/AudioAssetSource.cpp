#include "AudioDevice/AudioAssetSource.h"
#include "Lib/FrameTimingDiagnostics.h"
#include "Lib/ProducerCpuPhaseDiagnostics.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <deque>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <string_view>

#if defined(_WIN64)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#if defined(_M_X64) && !defined(_M_ARM64EC)
#include <emmintrin.h>
#include <share.h>
#endif
#include "Lib/NativePerformanceWin.h"
#if defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
#include <atomic>
#endif
#endif

#if defined(RTS_HAS_FFMPEG)
#include <span>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/mathematics.h>
#if defined(_M_X64) && !defined(_M_ARM64EC)
#include <libswresample/swresample.h>
#endif
}

#include "VideoDevice/FFmpeg/FFmpegAudioDecoder.h"
#endif

namespace
{
constexpr UnsignedInt OUTPUT_SAMPLE_RATE = 48000U;
constexpr UnsignedShort OUTPUT_CHANNELS = 2U;
constexpr std::size_t OUTPUT_BYTES_PER_FRAME = OUTPUT_CHANNELS * sizeof(std::int16_t);
constexpr UnsignedInt MAX_OUTPUT_FRAMES = OUTPUT_SAMPLE_RATE;
// Shell-map ambience commonly lasts four to seven seconds and may be played
// by many emitters. Keep complete PCM within the existing byte budget.
constexpr UnsignedInt MAX_CACHED_SAMPLE_FRAMES = 8U * OUTPUT_SAMPLE_RATE;

struct WaveInfo
{
	std::uint64_t dataOffset = 0;
	std::uint64_t dataBytes = 0;
	UnsignedInt sampleRate = 0;
	UnsignedShort channels = 0;
	UnsignedShort bitsPerSample = 0;
};

bool pathComponentEqualsIgnoreCase(const std::filesystem::path &left,
	const std::filesystem::path &right)
{
	const std::string leftText = left.string();
	const std::string rightText = right.string();
	if (leftText.size() != rightText.size()) {
		return false;
	}
	for (std::size_t index = 0; index < leftText.size(); ++index) {
		if (std::tolower(static_cast<unsigned char>(leftText[index]))
			!= std::tolower(static_cast<unsigned char>(rightText[index]))) {
			return false;
		}
	}
	return true;
}

bool isPathWithinRoot(const std::filesystem::path &root,
	const std::filesystem::path &candidate)
{
	auto rootPart = root.begin();
	auto candidatePart = candidate.begin();
	for (; rootPart != root.end(); ++rootPart, ++candidatePart) {
		if (candidatePart == candidate.end()
			|| !pathComponentEqualsIgnoreCase(*rootPart, *candidatePart)) {
			return false;
		}
	}
	return true;
}

bool readExact(std::ifstream &input, char *buffer, std::streamsize size)
{
	input.read(buffer, size);
	return input.good() && input.gcount() == size;
}

UnsignedShort readU16(const char *bytes)
{
	return static_cast<UnsignedShort>(static_cast<unsigned char>(bytes[0]))
		| static_cast<UnsignedShort>(static_cast<unsigned char>(bytes[1]) << 8U);
}

UnsignedInt readU32(const char *bytes)
{
	return static_cast<UnsignedInt>(static_cast<unsigned char>(bytes[0]))
		| (static_cast<UnsignedInt>(static_cast<unsigned char>(bytes[1])) << 8U)
		| (static_cast<UnsignedInt>(static_cast<unsigned char>(bytes[2])) << 16U)
		| (static_cast<UnsignedInt>(static_cast<unsigned char>(bytes[3])) << 24U);
}

bool readWaveInfo(const std::string &path, WaveInfo &info)
{
	info = {};
	std::ifstream input(path, std::ios::binary);
	if (!input.good()) {
		return false;
	}
	input.seekg(0, std::ios::end);
	const std::streamoff fileSize = input.tellg();
	if (fileSize < 12) {
		return false;
	}
	input.seekg(0, std::ios::beg);
	char header[12] = {};
	if (!readExact(input, header, sizeof(header))
		|| std::memcmp(header, "RIFF", 4) != 0
		|| std::memcmp(header + 8, "WAVE", 4) != 0) {
		return false;
	}

	bool hasFormat = false;
	bool hasData = false;
	while (input && static_cast<std::streamoff>(input.tellg()) >= 0
		&& static_cast<std::streamoff>(input.tellg()) + 8 <= fileSize) {
		char chunkHeader[8] = {};
		if (!readExact(input, chunkHeader, sizeof(chunkHeader))) {
			return false;
		}
		const UnsignedInt chunkBytes = readU32(chunkHeader + 4);
		const std::streamoff chunkOffset = input.tellg();
		if (chunkOffset < 0
			|| static_cast<std::uint64_t>(chunkOffset) > static_cast<std::uint64_t>(fileSize)
			|| static_cast<std::uint64_t>(chunkBytes)
			> static_cast<std::uint64_t>(fileSize - chunkOffset)) {
			return false;
		}
		if (std::memcmp(chunkHeader, "fmt ", 4) == 0) {
			if (chunkBytes < 16U) {
				return false;
			}
			char format[16] = {};
			if (!readExact(input, format, sizeof(format))) {
				return false;
			}
			if (readU16(format) != 1U || readU16(format + 2) == 0U
				|| readU32(format + 4) == 0U || readU16(format + 14) != 16U) {
				return false;
			}
			info.channels = readU16(format + 2);
			info.sampleRate = readU32(format + 4);
			info.bitsPerSample = readU16(format + 14);
			hasFormat = TRUE;
			input.seekg(chunkOffset + static_cast<std::streamoff>(chunkBytes), std::ios::beg);
		} else if (std::memcmp(chunkHeader, "data", 4) == 0) {
			info.dataOffset = static_cast<std::uint64_t>(chunkOffset);
			info.dataBytes = chunkBytes;
			hasData = TRUE;
			input.seekg(chunkOffset + static_cast<std::streamoff>(chunkBytes), std::ios::beg);
		} else {
			input.seekg(chunkOffset + static_cast<std::streamoff>(chunkBytes), std::ios::beg);
		}
		if ((chunkBytes & 1U) != 0U) {
			input.seekg(1, std::ios::cur);
		}
	}

	if (!hasFormat || !hasData || info.channels == 0 || info.channels > 2
		|| info.sampleRate == 0 || info.bitsPerSample != 16U) {
		return false;
	}
	const std::uint64_t bytesPerFrame = static_cast<std::uint64_t>(info.channels) * sizeof(std::int16_t);
	return bytesPerFrame != 0 && info.dataBytes >= bytesPerFrame
		&& info.dataBytes / bytesPerFrame <= (std::numeric_limits<std::uint64_t>::max)();
}

bool readWaveInfo(const std::vector<std::uint8_t> &bytes, WaveInfo &info)
{
	info = {};
	if (bytes.size() < 12U || std::memcmp(bytes.data(), "RIFF", 4) != 0
		|| std::memcmp(bytes.data() + 8U, "WAVE", 4) != 0) {
		return false;
	}
	bool hasFormat = false;
	bool hasData = false;
	std::size_t offset = 12U;
	while (offset + 8U <= bytes.size()) {
		const std::uint8_t *chunkHeader = bytes.data() + offset;
		const std::uint64_t chunkBytes = readU32(reinterpret_cast<const char *>(chunkHeader + 4U));
		const std::size_t chunkOffset = offset + 8U;
		if (chunkBytes > bytes.size() - chunkOffset) {
			return false;
		}
		if (std::memcmp(chunkHeader, "fmt ", 4) == 0) {
			if (chunkBytes < 16U) {
				return false;
			}
			const char *format = reinterpret_cast<const char *>(bytes.data() + chunkOffset);
			if (readU16(format) != 1U || readU16(format + 2) == 0U
				|| readU32(format + 4) == 0U || readU16(format + 14) != 16U) {
				return false;
			}
			info.channels = readU16(format + 2);
			info.sampleRate = readU32(format + 4);
			info.bitsPerSample = readU16(format + 14);
			hasFormat = true;
		} else if (std::memcmp(chunkHeader, "data", 4) == 0) {
			info.dataOffset = chunkOffset;
			info.dataBytes = chunkBytes;
			hasData = true;
		}
		const std::size_t paddedBytes = static_cast<std::size_t>(chunkBytes + (chunkBytes & 1U));
		if (paddedBytes > bytes.size() - chunkOffset) {
			return false;
		}
		offset = chunkOffset + paddedBytes;
	}

	if (!hasFormat || !hasData || info.channels == 0 || info.channels > 2
		|| info.sampleRate == 0 || info.bitsPerSample != 16U) {
		return false;
	}
	const std::uint64_t bytesPerFrame = static_cast<std::uint64_t>(info.channels) * sizeof(std::int16_t);
	return bytesPerFrame != 0 && info.dataOffset <= bytes.size()
		&& info.dataBytes <= bytes.size() - info.dataOffset
		&& info.dataBytes >= bytesPerFrame;
}

bool decodeWaveBuffer(const std::vector<std::uint8_t> &bytes, AudioPcmChunk &chunk,
	UnsignedInt maxFrames, UnsignedInt startFrame)
{
	chunk = {};
	if (maxFrames == 0 || maxFrames > MAX_OUTPUT_FRAMES) {
		return false;
	}
	WaveInfo info;
	if (!readWaveInfo(bytes, info)) {
		return false;
	}
	const std::uint64_t sourceBytesPerFrame =
		static_cast<std::uint64_t>(info.channels) * sizeof(std::int16_t);
	const std::uint64_t sourceFrames = info.dataBytes / sourceBytesPerFrame;
	const std::uint64_t targetFrames = (sourceFrames * OUTPUT_SAMPLE_RATE
		+ info.sampleRate / 2U) / info.sampleRate;
	if (targetFrames == 0 || startFrame >= targetFrames) {
		return false;
	}
	const std::uint64_t requestedFrames = std::min<std::uint64_t>(maxFrames, targetFrames - startFrame);
	const std::uint64_t firstSourceFrame =
		(static_cast<std::uint64_t>(startFrame) * info.sampleRate) / OUTPUT_SAMPLE_RATE;
	const std::uint64_t lastTargetFrame = static_cast<std::uint64_t>(startFrame) + requestedFrames - 1U;
	const std::uint64_t lastSourceFrame =
		(lastTargetFrame * info.sampleRate) / OUTPUT_SAMPLE_RATE;
	const std::uint64_t sourceFrameCount = lastSourceFrame - firstSourceFrame + 1U;
	const std::uint64_t sourceBytes = sourceFrameCount * sourceBytesPerFrame;
	if (sourceBytes > 4U * 1024U * 1024U
		|| firstSourceFrame > sourceFrames || sourceFrameCount > sourceFrames - firstSourceFrame) {
		return false;
	}
	const std::uint64_t sourceOffset = info.dataOffset + firstSourceFrame * sourceBytesPerFrame;
	if (sourceOffset > bytes.size() || sourceBytes > bytes.size() - sourceOffset) {
		return false;
	}

	chunk.sampleRate = OUTPUT_SAMPLE_RATE;
	chunk.channels = OUTPUT_CHANNELS;
	chunk.sourceChannels = info.channels;
	chunk.format = AudioPcmFormat::SIGNED_16_INTERLEAVED_LITTLE_ENDIAN;
	chunk.startSample = startFrame;
	chunk.frameCount = static_cast<UnsignedInt>(requestedFrames);
	chunk.data.resize(static_cast<std::size_t>(requestedFrames) * OUTPUT_BYTES_PER_FRAME);
	for (std::uint64_t target = 0; target < requestedFrames; ++target) {
		const std::uint64_t absoluteTarget = static_cast<std::uint64_t>(startFrame) + target;
		const std::uint64_t sourceFrame =
			(absoluteTarget * info.sampleRate) / OUTPUT_SAMPLE_RATE - firstSourceFrame;
		const std::size_t sourceOffsetInBuffer = static_cast<std::size_t>(sourceFrame * sourceBytesPerFrame);
		const std::int16_t left = static_cast<std::int16_t>(
			static_cast<std::uint16_t>(bytes[static_cast<std::size_t>(sourceOffset) + sourceOffsetInBuffer])
			| (static_cast<std::uint16_t>(bytes[static_cast<std::size_t>(sourceOffset) + sourceOffsetInBuffer + 1U]) << 8U));
		const std::int16_t right = info.channels == 1
			? left
			: static_cast<std::int16_t>(
				static_cast<std::uint16_t>(bytes[static_cast<std::size_t>(sourceOffset) + sourceOffsetInBuffer + 2U])
				| (static_cast<std::uint16_t>(bytes[static_cast<std::size_t>(sourceOffset) + sourceOffsetInBuffer + 3U]) << 8U));
		const std::size_t outputOffset = static_cast<std::size_t>(target) * OUTPUT_BYTES_PER_FRAME;
		chunk.data[outputOffset] = static_cast<std::uint8_t>(left & 0xff);
		chunk.data[outputOffset + 1U] = static_cast<std::uint8_t>((left >> 8) & 0xff);
		chunk.data[outputOffset + 2U] = static_cast<std::uint8_t>(right & 0xff);
		chunk.data[outputOffset + 3U] = static_cast<std::uint8_t>((right >> 8) & 0xff);
	}
	return TRUE;
}

bool decodeWave(const std::string &path, AudioPcmChunk &chunk,
	UnsignedInt maxFrames, UnsignedInt startFrame)
{
	chunk = {};
	if (maxFrames == 0 || maxFrames > MAX_OUTPUT_FRAMES) {
		return false;
	}
	WaveInfo info;
	if (!readWaveInfo(path, info)) {
		return false;
	}
	const std::uint64_t sourceBytesPerFrame =
		static_cast<std::uint64_t>(info.channels) * sizeof(std::int16_t);
	const std::uint64_t sourceFrames = info.dataBytes / sourceBytesPerFrame;
	const std::uint64_t targetFrames = (sourceFrames * OUTPUT_SAMPLE_RATE
		+ info.sampleRate / 2U) / info.sampleRate;
	if (targetFrames == 0 || startFrame >= targetFrames) {
		return false;
	}
	const std::uint64_t requestedFrames = std::min<std::uint64_t>(maxFrames, targetFrames - startFrame);
	const std::uint64_t firstSourceFrame =
		(static_cast<std::uint64_t>(startFrame) * info.sampleRate) / OUTPUT_SAMPLE_RATE;
	const std::uint64_t lastTargetFrame = static_cast<std::uint64_t>(startFrame) + requestedFrames - 1U;
	const std::uint64_t lastSourceFrame =
		(lastTargetFrame * info.sampleRate) / OUTPUT_SAMPLE_RATE;
	const std::uint64_t sourceFrameCount = lastSourceFrame - firstSourceFrame + 1U;
	const std::uint64_t sourceBytes = sourceFrameCount * sourceBytesPerFrame;
	if (sourceBytes > 4U * 1024U * 1024U
		|| firstSourceFrame > sourceFrames || sourceFrameCount > sourceFrames - firstSourceFrame) {
		return false;
	}

	std::ifstream input(path, std::ios::binary);
	if (!input.good()) {
		return false;
	}
	const std::uint64_t sourceOffset = info.dataOffset + firstSourceFrame * sourceBytesPerFrame;
	if (sourceOffset > (std::numeric_limits<std::streamoff>::max)()) {
		return false;
	}
	input.seekg(static_cast<std::streamoff>(sourceOffset), std::ios::beg);
	std::vector<std::uint8_t> source(static_cast<std::size_t>(sourceBytes));
	input.read(reinterpret_cast<char *>(source.data()), static_cast<std::streamsize>(source.size()));
	if (!input.good() && input.gcount() != static_cast<std::streamsize>(source.size())) {
		return false;
	}

	chunk.sampleRate = OUTPUT_SAMPLE_RATE;
	chunk.channels = OUTPUT_CHANNELS;
	chunk.sourceChannels = info.channels;
	chunk.format = AudioPcmFormat::SIGNED_16_INTERLEAVED_LITTLE_ENDIAN;
	chunk.startSample = startFrame;
	chunk.frameCount = static_cast<UnsignedInt>(requestedFrames);
	chunk.data.resize(static_cast<std::size_t>(requestedFrames) * OUTPUT_BYTES_PER_FRAME);
	for (std::uint64_t target = 0; target < requestedFrames; ++target) {
		const std::uint64_t absoluteTarget = static_cast<std::uint64_t>(startFrame) + target;
		const std::uint64_t sourceFrame =
			(absoluteTarget * info.sampleRate) / OUTPUT_SAMPLE_RATE - firstSourceFrame;
		const std::size_t sourceOffsetInBuffer =
			static_cast<std::size_t>(sourceFrame * sourceBytesPerFrame);
		const std::int16_t left = static_cast<std::int16_t>(
			static_cast<std::uint16_t>(source[sourceOffsetInBuffer])
			| (static_cast<std::uint16_t>(source[sourceOffsetInBuffer + 1U]) << 8U));
		const std::int16_t right = info.channels == 1
			? left
			: static_cast<std::int16_t>(
				static_cast<std::uint16_t>(source[sourceOffsetInBuffer + 2U])
				| (static_cast<std::uint16_t>(source[sourceOffsetInBuffer + 3U]) << 8U));
		const std::size_t outputOffset = static_cast<std::size_t>(target) * OUTPUT_BYTES_PER_FRAME;
		chunk.data[outputOffset] = static_cast<std::uint8_t>(left & 0xff);
		chunk.data[outputOffset + 1U] = static_cast<std::uint8_t>((left >> 8) & 0xff);
		chunk.data[outputOffset + 2U] = static_cast<std::uint8_t>(right & 0xff);
		chunk.data[outputOffset + 3U] = static_cast<std::uint8_t>((right >> 8) & 0xff);
	}
	return TRUE;
}

#if defined(RTS_HAS_FFMPEG)
class CapturePcmSink final : public AudioPcmSink
{
public:
	CapturePcmSink(UnsignedInt startFrame, UnsignedInt maxFrames) :
		m_startFrame(startFrame), m_maxFrames(maxFrames),
		m_endFrame(static_cast<std::uint64_t>(startFrame) + maxFrames),
		m_collectedFrames(0), m_done(FALSE)
	{
	}

	AudioPcmSubmitResult submit(AudioPcmChunk &&source) override
	{
		if (m_done || source.channels != OUTPUT_CHANNELS
			|| source.sampleRate != OUTPUT_SAMPLE_RATE
			|| source.frameCount == 0) {
			return AudioPcmSubmitResult::ACCEPTED;
		}
		const std::uint64_t sourceStart = source.startSample < 0
			? 0U : static_cast<std::uint64_t>(source.startSample);
		const std::uint64_t sourceEnd = sourceStart + source.frameCount;
		const std::uint64_t copyStart = std::max<std::uint64_t>(sourceStart, m_startFrame);
		const std::uint64_t copyEnd = std::min<std::uint64_t>(sourceEnd, m_endFrame);
		if (copyEnd > copyStart) {
			const std::uint64_t copyFrames = copyEnd - copyStart;
			if (copyFrames > static_cast<std::uint64_t>(m_maxFrames) - m_collectedFrames) {
				return AudioPcmSubmitResult::FAILED;
			}
			const std::size_t sourceOffset = static_cast<std::size_t>(copyStart - sourceStart) * OUTPUT_BYTES_PER_FRAME;
			const std::size_t copyBytes = static_cast<std::size_t>(copyFrames) * OUTPUT_BYTES_PER_FRAME;
			if (sourceOffset > source.data.size() || copyBytes > source.data.size() - sourceOffset) {
				return AudioPcmSubmitResult::FAILED;
			}
			if (m_chunk.data.empty()) {
				m_chunk.sampleRate = OUTPUT_SAMPLE_RATE;
				m_chunk.channels = OUTPUT_CHANNELS;
				m_chunk.sourceChannels = source.sourceChannels;
				m_chunk.format = AudioPcmFormat::SIGNED_16_INTERLEAVED_LITTLE_ENDIAN;
				m_chunk.startSample = m_startFrame;
			} else if (m_chunk.sourceChannels != source.sourceChannels) {
				m_chunk.sourceChannels = 0;
			}
			m_chunk.data.insert(m_chunk.data.end(), source.data.begin() + sourceOffset,
				source.data.begin() + sourceOffset + copyBytes);
			m_collectedFrames += static_cast<UnsignedInt>(copyEnd - copyStart);
		}
		if (sourceEnd >= m_endFrame) {
			m_done = TRUE;
		}
		return AudioPcmSubmitResult::ACCEPTED;
	}

	void reset(std::uint64_t) override
	{
		m_chunk = {};
		m_collectedFrames = 0;
		m_done = FALSE;
	}

	Bool isComplete() const { return m_done; }
	Bool hasData() const { return m_collectedFrames != 0; }
	AudioPcmChunk take()
	{
		m_chunk.frameCount = m_collectedFrames;
		return std::move(m_chunk);
	}

	private:
	UnsignedInt m_startFrame;
	UnsignedInt m_maxFrames;
	std::uint64_t m_endFrame;
	UnsignedInt m_collectedFrames;
	Bool m_done;
	AudioPcmChunk m_chunk;
};

struct MemoryFFmpegInput
{
	std::span<const std::uint8_t> bytes;
	std::size_t position = 0;
};

#if defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
UnsignedInt g_ffmpegReadFrameFailureAfter =
	(std::numeric_limits<UnsignedInt>::max)();
UnsignedInt g_ffmpegReadFrameSuccesses = 0;

bool interruptPacketRead()
{
	if (g_ffmpegReadFrameFailureAfter != (std::numeric_limits<UnsignedInt>::max)()) {
		if (g_ffmpegReadFrameSuccesses >= g_ffmpegReadFrameFailureAfter) {
			return true;
		}
		++g_ffmpegReadFrameSuccesses;
	}
	return false;
}
#endif

int readFFmpegFrame(AVFormatContext *format, AVPacket *packet)
{
#if defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
	if (interruptPacketRead()) return AVERROR(EIO);
#endif
	return av_read_frame(format, packet);
}

int readMemoryFFmpeg(void *opaque, std::uint8_t *buffer, int bufferSize)
{
	MemoryFFmpegInput *input = static_cast<MemoryFFmpegInput *>(opaque);
	if (input == nullptr || input->bytes.empty() || buffer == nullptr || bufferSize <= 0
		|| input->position > input->bytes.size()) {
		return AVERROR(EINVAL);
	}
	const std::size_t available = input->bytes.size() - input->position;
	const std::size_t count = std::min<std::size_t>(available,
		static_cast<std::size_t>(bufferSize));
	if (count == 0) {
		return AVERROR_EOF;
	}
	std::memcpy(buffer, input->bytes.data() + input->position, count);
	input->position += count;
	return static_cast<int>(count);
}

int64_t seekMemoryFFmpeg(void *opaque, int64_t offset, int whence)
{
	MemoryFFmpegInput *input = static_cast<MemoryFFmpegInput *>(opaque);
	if (input == nullptr || input->bytes.empty()) {
		return AVERROR(EINVAL);
	}
	if ((whence & AVSEEK_SIZE) != 0) {
		if (input->bytes.size() > static_cast<std::size_t>((std::numeric_limits<int64_t>::max)())) {
			return AVERROR(EOVERFLOW);
		}
		return static_cast<int64_t>(input->bytes.size());
	}
	if (input->bytes.size() > static_cast<std::size_t>((std::numeric_limits<int64_t>::max)())) {
		return AVERROR(EOVERFLOW);
	}
	whence &= ~AVSEEK_FORCE;
	int64_t base = 0;
	if (whence == SEEK_CUR) {
		base = static_cast<int64_t>(input->position);
	} else if (whence == SEEK_END) {
		base = static_cast<int64_t>(input->bytes.size());
	} else if (whence != SEEK_SET) {
		return AVERROR(EINVAL);
	}
	if ((offset > 0 && base > (std::numeric_limits<int64_t>::max)() - offset)
		|| (offset < 0 && offset < -base)) {
		return AVERROR(EOVERFLOW);
	}
	const int64_t target = base + offset;
	if (target < 0 || target > static_cast<int64_t>(input->bytes.size())) {
		return AVERROR(EIO);
	}
	input->position = static_cast<std::size_t>(target);
	return target;
}

int findAudioStreamInfo(AVFormatContext *format, bool limited = false)
{
	rts::frame_timing::Scope timing(rts::frame_timing::AudioFfmpegProbe);
	rts::producer_cpu::Scope probe(limited ? rts::producer_cpu::AudioLimitedProbe
		: rts::producer_cpu::AudioFormatProbe);
	return avformat_find_stream_info(format, nullptr);
}

#if defined(_WIN64)
#if defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
thread_local unsigned limitedProbes = 0;
#endif

// FFmpeg bf1b838f2a, wavdec.c:handle_stream_probing and
// demux.c:set_codec_from_probe_data. S16LE requests up to 32 packets of
// repeated format detection. Recheck the score rules before widening this.
bool knownWaveProbeRules()
{
	return avformat_version() == AV_VERSION_INT(63, 1, 101)
		&& avcodec_version() == AV_VERSION_INT(63, 1, 101);
}

#if defined(_M_X64) && !defined(_M_ARM64EC)
#if defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
thread_local unsigned waveOpens = 0;
#endif

bool knownWaveRuntime()
{
	return LIBAVFORMAT_VERSION_INT == AV_VERSION_INT(63, 1, 101)
		&& LIBAVCODEC_VERSION_INT == AV_VERSION_INT(63, 1, 101)
		&& LIBAVUTIL_VERSION_INT == AV_VERSION_INT(61, 1, 101)
		&& LIBSWRESAMPLE_VERSION_INT == AV_VERSION_INT(7, 1, 101)
		&& knownWaveProbeRules() && avutil_version() == AV_VERSION_INT(61, 1, 101)
		&& swresample_version() == AV_VERSION_INT(7, 1, 101)
		&& avcodec_find_decoder(AV_CODEC_ID_PCM_S16LE) != nullptr;
}

// Record virtual sample decoder opens (including uncached retries) on the
// instrumented producer only. No per-effect file I/O or playback callbacks.
struct WaveCoverage
{
	unsigned attempts = 0, direct = 0;
	char path[MAX_PATH + 64] = {};

	explicit WaveCoverage(const char *directory)
	{
		std::snprintf(path, sizeof(path), "%s\\producer-wave-%lu-%lu.csv",
			directory, GetCurrentProcessId(), GetTickCount());
	}

	~WaveCoverage()
	{
		if (FILE *file = _fsopen(path, "wx", _SH_DENYWR)) {
			std::fprintf(file, "virtual_sample_opens,direct_pcm,ffmpeg_fallback\n%u,%u,%u\n",
				attempts, direct, attempts - direct);
			std::fclose(file);
		}
	}
};

void recordWaveOpen(bool direct)
{
	const auto *producer = rts::producer_cpu::Selected();
	if (!producer || producer->hitchTrace) return;
	static WaveCoverage totals(producer->directory);
	++totals.attempts;
	if (direct) ++totals.direct;
}
#endif

bool sampleProbeEnabled()
{
#if defined(_M_X64) && !defined(_M_ARM64EC)
	return rts::performance::UseNativeDefaults() && rts::performance::IsOne(rts::performance::Option("RTS_AUDIO_SAMPLE"));
#else
	return false;
#endif
}

// A fixed broadcast-wave v0 metadata tail used by archive samples. Do
// not skip over an unknown tag, an extension, or a second data chunk.
// The WAV demuxer still receives the entire file and parses its metadata.
bool knownBextTail(const char *tag, std::size_t bytes)
{
	static constexpr struct { char name[5]; unsigned size; } layout[] = {
		{ "bext", 602 }, { "minf", 16 }, { "elmo", 338 },
		{ "regn", 92 }, { "ovwf", 4 }, { "umid", 24 }
	};
	if (bytes != 1124 || readU16(tag + 8 + 346) != 0) return false;
	for (const auto &chunk : layout) {
		if (bytes < 8 + chunk.size || std::memcmp(tag, chunk.name, 4)
			|| readU32(tag + 4) != chunk.size) return false;
		tag += 8 + chunk.size;
		bytes -= 8 + chunk.size;
	}
	return bytes == 0;
}

// FFmpeg bf1b838f2a: adts_aac_probe needs an ADTS header at byte zero.
// Retain that exclusion even after leading zeros. mp3_read_probe skips
// zeros but needs a run of frame sizes from the first nonzero byte.
// avpriv_mpegaudio_decode_header rejects reserved fields and returns a
// nonzero result for free bitrate. Both terminate that run at every length.
bool possibleMpegOrAdtsHeader(const char *data, std::size_t size)
{
	if (size < 4) return true;
	const unsigned second = static_cast<unsigned char>(data[1]);
	const unsigned third = static_cast<unsigned char>(data[2]);
	if ((second & 0xf6) == 0xf0) return true;
	return (second & 0xe0) == 0xe0 && (second & 6) != 0 &&
		(third & 0xf0) != 0 && (third & 0xf0) != 0xf0 && (third & 0x0c) != 0x0c;
}

// DTS (including 14-bit and extension streams) and TrueHD can start
// later in the payload. Reject even one candidate at any byte alignment.
constexpr unsigned waveSync[] = {
	0x0180fe7fU, 0x80017ffeU, 0x00e8ff1fU, 0xe8001fffU, 0x25205864U, 0xba6f72f8U
};

bool hasWaveSync(const char *data, std::size_t size)
{
	for (std::size_t i = 0; i + 4 <= size; ++i) {
		switch (readU32(data + i)) {
		case waveSync[0]: case waveSync[1]: case waveSync[2]:
		case waveSync[3]: case waveSync[4]: case waveSync[5]:
			return true;
		}
	}
	return false;
}

#if defined(_M_X64) && !defined(_M_ARM64EC)
__m128i wavePrefixes(const char *data)
{
	const auto words = _mm_loadu_si128(reinterpret_cast<const __m128i *>(data));
	const auto match = [&](unsigned sync) {
		return _mm_cmpeq_epi16(words, _mm_set1_epi16(static_cast<short>(sync)));
	};
	const auto a = _mm_or_si128(match(waveSync[0]), match(waveSync[1]));
	const auto b = _mm_or_si128(match(waveSync[2]), match(waveSync[3]));
	const auto c = _mm_or_si128(match(waveSync[4]), match(waveSync[5]));
	return _mm_or_si128(_mm_or_si128(a, b), c);
}
#endif

bool unambiguousPcm(const char *data, std::size_t size, bool pilot)
{
	// A score above AVPROBE_SCORE_EXTENSION can reclassify audio even in
	// a valid RIFF file. ID3 can move the start for every detector.
	if (size < 4 || !std::memcmp(data, "ID3", 3)) return false;
	const unsigned first = readU16(data);
	if ((first & 0xff) == 0x56 || first == 0x770b || first == 0x0b77 || first == 0x1001) return false;
	std::size_t i = 0;
	while (i < size && !data[i]) ++i;
	if (i < size && static_cast<unsigned char>(data[i]) == 0xff &&
		(!pilot || possibleMpegOrAdtsHeader(data + i, size - i))) return false;

#if defined(_M_X64) && !defined(_M_ARM64EC)
	if (pilot) {
		// Check even and odd two-byte prefixes. A match needs a full
		// scalar check. The last start at byte 15 needs bytes 15..18.
		while (size >= 19) {
			const auto candidates = _mm_or_si128(wavePrefixes(data), wavePrefixes(data + 1));
			if (_mm_movemask_epi8(candidates) && hasWaveSync(data, 19)) return false;
			data += 16;
			size -= 16;
		}
	}
#endif
	return !hasWaveSync(data, size);
}

bool canLimitPcmProbe(const std::vector<std::uint8_t> &bytes, WaveInfo &info)
{
	rts::producer_cpu::Scope proof(rts::producer_cpu::AudioPcmProof);
	if (!rts::performance::Enabled(L"RTS_PCM_STREAM")
		|| !knownWaveProbeRules() || bytes.size() < 44 || bytes.size() > 2U * 1024 * 1024) return false;
	const char *p = reinterpret_cast<const char *>(bytes.data());
	if (std::memcmp(p, "RIFF", 4) || readU32(p + 4) != bytes.size() - 8
		|| std::memcmp(p + 8, "WAVEfmt ", 8) || readU32(p + 16) != 16
		|| readU16(p + 20) != 1 || readU16(p + 34) != 16 || std::memcmp(p + 36, "data", 4)) return false;
	const unsigned channels = readU16(p + 22);
	const unsigned rate = readU32(p + 24);
	const unsigned length = readU32(p + 40);
	if ((channels != 1 && channels != 2) || (rate != 22050 && rate != 44100)
		|| readU16(p + 32) != channels * 2 || readU32(p + 28) != rate * channels * 2
		|| length < 4 || length > bytes.size() - 44 || length % (channels * 2)) return false;

	const bool pilot = sampleProbeEnabled();
	// Only verified metadata can follow the single PCM data chunk.
	for (std::size_t pos = 44 + length; pos < bytes.size();) {
		if (bytes.size() - pos < 12) return false;
		const char *tag = p + pos;
		if (pilot && !std::memcmp(tag, "bext", 4)) {
			if (!knownBextTail(tag, bytes.size() - pos)) return false;
			break;
		}
		const unsigned n = readU32(tag + 4);
		if (n < 4 || (n & 1) || n > bytes.size() - pos - 8) return false;
		if (!std::memcmp(tag, "cue ", 4)) {
			if (readU32(tag + 8) * 24ULL + 4 != n) return false;
		} else {
			if (std::memcmp(tag, "LIST", 4) ||
				(std::memcmp(tag + 8, "INFO", 4) && std::memcmp(tag + 8, "adtl", 4))) return false;
			for (std::size_t sub = 4; sub < n;) {
				if (n - sub < 8) return false;
				const std::size_t span = readU32(tag + 8 + sub + 4);
				if (span + (span & 1) > n - sub - 8) return false;
				sub += 8 + span + (span & 1);
			}
		}
		pos += 8 + n;
	}
	info = { 44, length, rate, static_cast<UnsignedShort>(channels), 16 };
	return unambiguousPcm(p + 44, length, pilot);
}

#if defined(_M_X64) && !defined(_M_ARM64EC)
// Called only after canLimitPcmProbe. That proof still relies on FFmpeg
// opening the container, checking for S/PDIF and interpreting metadata.
bool canReadWavePackets(const std::vector<std::uint8_t> &bytes, const WaveInfo &info)
{
	if (!knownWaveRuntime()) return false;
	const auto end = info.dataOffset + info.dataBytes;
	if (end != bytes.size() && !knownBextTail(
		reinterpret_cast<const char *>(bytes.data() + end), bytes.size() - end)) return false;

	// wavdec.c:set_spdif probes up to 64 KiB starting at the data chunk,
	// including any trailing tags. Reject a single IEC 61937 preamble.
	constexpr std::uint8_t sync[] = { 0x72, 0xf8, 0x1f, 0x4e };
	const auto *begin = bytes.data() + info.dataOffset;
	const auto *limit = begin + (std::min<std::size_t>)(65536, bytes.size() - info.dataOffset);
	if (std::search(begin, limit, sync, sync + sizeof(sync)) != limit) return false;

	// Keep the first padded container check. ACT and other formats can
	// outrank a valid RIFF header. No retry on a tie or a different winner.
	constexpr int prefixSize = 2048;
	std::uint8_t prefix[prefixSize + AVPROBE_PADDING_SIZE];
	AVProbeData probe = {};
	probe.filename = "";
	probe.buf = prefix;
	probe.buf_size = static_cast<int>((std::min<std::size_t>)(prefixSize, bytes.size()));
	std::memcpy(prefix, bytes.data(), probe.buf_size);
	std::memset(prefix + probe.buf_size, 0, AVPROBE_PADDING_SIZE);
	int score = 0;
	const auto *format = av_probe_input_format3(&probe, 1, &score);
	return format && format->name && score == AVPROBE_SCORE_MAX - 1 && !std::strcmp(format->name, "wav");
}
#endif

bool confirmedPcm(const AVFormatContext &format, const WaveInfo &info)
{
	if (!format.iformat || !format.iformat->name || std::strcmp(format.iformat->name, "wav") || format.nb_streams != 1
		|| !format.streams || !format.streams[0]) return false;
	const AVStream &stream = *format.streams[0];
	const AVCodecParameters *p = stream.codecpar;
	const int rate = static_cast<int>(info.sampleRate);
	const int align = 2 * info.channels;
	return p && p->codec_type == AVMEDIA_TYPE_AUDIO && p->codec_id == AV_CODEC_ID_PCM_S16LE
		&& p->codec_tag == 1 && p->format == AV_SAMPLE_FMT_S16 && !p->extradata_size
		&& p->sample_rate == rate && p->ch_layout.nb_channels == info.channels
		&& p->bits_per_coded_sample == 16 && p->block_align == align && p->bit_rate == 8 * align * rate
		&& stream.time_base.num == 1 && stream.time_base.den == rate
		&& stream.duration == static_cast<int64_t>(info.dataBytes / align)
		&& format.duration == av_rescale_q(stream.duration, stream.time_base, AV_TIME_BASE_Q);
}
#endif

bool openMemoryFFmpeg(std::span<const std::uint8_t> bytes,
	MemoryFFmpegInput &input, AVFormatContext *&format, AVIOContext *&avio, bool limitProbe = false)
{
	format = nullptr;
	avio = nullptr;
	if (bytes.empty()) {
		return false;
	}
	input.bytes = bytes;
	input.position = 0;
	format = avformat_alloc_context();
	if (format == nullptr) {
		return false;
	}
	constexpr int IO_BUFFER_SIZE = 64 * 1024;
	std::uint8_t *buffer = static_cast<std::uint8_t *>(av_malloc(IO_BUFFER_SIZE));
	if (buffer == nullptr) {
		avformat_free_context(format);
		format = nullptr;
		return false;
	}
	avio = avio_alloc_context(buffer, IO_BUFFER_SIZE, 0, &input,
		&readMemoryFFmpeg, nullptr, &seekMemoryFFmpeg);
	if (avio == nullptr) {
		av_free(buffer);
		avformat_free_context(format);
		format = nullptr;
		return false;
	}
	format->pb = avio;
	format->flags |= AVFMT_FLAG_CUSTOM_IO;
	if (limitProbe) format->max_probe_packets = 1;
	if (avformat_open_input(&format, nullptr, nullptr, nullptr) < 0 || format == nullptr) {
		return false;
	}
	return findAudioStreamInfo(format, limitProbe) >= 0;
}

void closeMemoryFFmpeg(AVFormatContext *&format, AVIOContext *&avio)
{
	if (format != nullptr) {
		avformat_close_input(&format);
	}
	if (avio != nullptr) {
		av_freep(&avio->buffer);
		avio_context_free(&avio);
	}
}

class SequentialPcmSink final : public AudioPcmSink
{
public:
	static constexpr UnsignedInt MAX_PENDING_FRAMES =
		2U * FFmpegAudioDecoder::MAX_CHUNK_FRAMES;

	AudioPcmSubmitResult submit(AudioPcmChunk &&source) override
	{
		if (source.sampleRate != OUTPUT_SAMPLE_RATE || source.channels != OUTPUT_CHANNELS
			|| source.format != AudioPcmFormat::SIGNED_16_INTERLEAVED_LITTLE_ENDIAN
			|| source.frameCount == 0U
			|| source.frameCount > MAX_PENDING_FRAMES - m_pendingFrames
			|| source.frameCount > (std::numeric_limits<std::size_t>::max)()
			/ OUTPUT_BYTES_PER_FRAME
			|| source.data.size() != static_cast<std::size_t>(source.frameCount)
			* OUTPUT_BYTES_PER_FRAME) {
			return AudioPcmSubmitResult::FAILED;
		}
		m_pendingFrames += source.frameCount;
		m_pending.push_back(std::move(source));
		return AudioPcmSubmitResult::ACCEPTED;
	}

	void reset(std::uint64_t) override
	{
		m_pending.clear();
		m_pendingFrames = 0;
	}

	UnsignedInt pendingFrames() const { return m_pendingFrames; }

	void appendPending(UnsignedInt maxFrames, AudioPcmChunk &chunk)
	{
		// submit() verified the format and exact byte count. Reserve only
		// available frames and append directly after any packet remainder.
		const auto framesToAppend = (std::min)(maxFrames - chunk.frameCount, m_pendingFrames);
		chunk.data.reserve(static_cast<std::size_t>(chunk.frameCount + framesToAppend)
			* OUTPUT_BYTES_PER_FRAME);
		while (!m_pending.empty() && chunk.frameCount < maxFrames) {
			AudioPcmChunk &source = m_pending.front();
			const UnsignedInt frames = (std::min)(maxFrames - chunk.frameCount,
				source.frameCount);
			const std::size_t bytes = static_cast<std::size_t>(frames)
				* OUTPUT_BYTES_PER_FRAME;
			if (chunk.frameCount == 0U) {
				chunk.sampleRate = source.sampleRate;
				chunk.channels = source.channels;
				chunk.sourceChannels = source.sourceChannels;
				chunk.format = source.format;
				chunk.startSample = source.startSample;
				chunk.generation = source.generation;
				chunk.sequence = source.sequence;
				chunk.discontinuity = source.discontinuity;
			} else {
				if (chunk.sourceChannels != source.sourceChannels) {
					chunk.sourceChannels = 0;
				}
				const bool hasExpectedStart = chunk.startSample <=
					(std::numeric_limits<std::int64_t>::max)()
					- static_cast<std::int64_t>(chunk.frameCount);
				if (!hasExpectedStart || source.startSample != chunk.startSample
					+ static_cast<std::int64_t>(chunk.frameCount)) {
					chunk.discontinuity = true;
				}
				chunk.discontinuity = chunk.discontinuity || source.discontinuity;
			}
			chunk.data.insert(chunk.data.end(), source.data.begin(), source.data.begin() + bytes);
			chunk.frameCount += frames;
			m_pendingFrames -= frames;
			if (frames == source.frameCount) {
				m_pending.pop_front();
			} else {
				source.data.erase(source.data.begin(), source.data.begin() + bytes);
				source.frameCount -= frames;
				if (source.startSample <= (std::numeric_limits<std::int64_t>::max)()
					- static_cast<std::int64_t>(frames)) {
					source.startSample += static_cast<std::int64_t>(frames);
				}
				source.discontinuity = false;
			}
		}
	}

private:
	std::deque<AudioPcmChunk> m_pending;
	UnsignedInt m_pendingFrames = 0;
};

class FFmpegPcmStream final : public AudioPcmStream
{
public:
	FFmpegPcmStream() = default;
	~FFmpegPcmStream() override { close(); }

	FFmpegPcmStream(const FFmpegPcmStream &) = delete;
	FFmpegPcmStream &operator=(const FFmpegPcmStream &) = delete;

	bool openPath(const std::string &path)
	{
		close();
		if (path.empty() || avformat_open_input(&m_format, path.c_str(), nullptr, nullptr) < 0
			|| m_format == nullptr || findAudioStreamInfo(m_format) < 0) {
			close();
			return false;
		}
		return initialize();
	}

	bool openBytes(std::vector<std::uint8_t> &&bytes,
		AudioVirtualFileSource::OwnedBytes &&owned, bool sample)
	{
		close();
		m_bytes = std::move(bytes);
		m_owned = std::move(owned);
#if defined(_WIN64)
		WaveInfo info;
		const bool limited = sample && canLimitPcmProbe(m_bytes, info);
#if defined(_M_X64) && !defined(_M_ARM64EC)
		if (sample && rts::performance::UseNativeDefaults()
			&& rts::performance::IsOne(std::getenv("RTS_AUDIO_WAVE"))) {
			const bool direct = limited && canReadWavePackets(m_bytes, info) && initializeWave(info);
			recordWaveOpen(direct);
			if (direct) return true;
		}
#endif
		if (limited) {
			if (openMemoryFFmpeg(m_bytes, m_memoryInput, m_format, m_avio, true)
				&& confirmedPcm(*m_format, info)) {
#if defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
				++limitedProbes;
#endif
				return initialize();
			}
			// Includes S/PDIF recognition and any unexpected demuxer result.
			// Retry with a fresh AVIO cursor over the very same archive bytes.
			closeMemoryFFmpeg(m_format, m_avio);
		}
#else
		(void)sample;
#endif
		// AVIO only borrows this view. Both storage forms are held by this
		// stream, independent of the provider and any later source change.
		std::span<const std::uint8_t> input = m_bytes;
		if (m_owned.data) {
			input = { reinterpret_cast<const std::uint8_t *>(m_owned.data.get()), m_owned.size };
		}
		if (!openMemoryFFmpeg(input, m_memoryInput, m_format, m_avio)) {
			close();
			return false;
		}
		return initialize();
	}

#if defined(_M_X64) && !defined(_M_ARM64EC)
	// Leave the queued packets in the normal sink. readPcm still chooses
	// the exact chunk boundaries, timestamps and discontinuity markers.
	bool prime()
	{
		// Leave room below the existing 96k ceiling for the last packet.
		// A short input, overflow or decode error discards the whole hint.
		constexpr unsigned target = SequentialPcmSink::MAX_PENDING_FRAMES - 8192U;
		return decodeUntil(target) && m_sink.pendingFrames() >= target && !m_eof;
	}

	bool matches(std::span<const std::uint8_t> bytes) const
	{
		const auto *data = m_owned.data
			? reinterpret_cast<const std::uint8_t *>(m_owned.data.get()) : m_bytes.data();
		return bytes.size() == (m_owned.data ? m_owned.size : m_bytes.size())
			&& std::memcmp(data, bytes.data(), bytes.size()) == 0;
	}
#endif

	UnsignedInt sampleRate() const override { return OUTPUT_SAMPLE_RATE; }
	Real durationMS() const override { return m_durationMS; }
	Bool isEnded() const override
	{
		return m_eof && m_sink.pendingFrames() == 0U ? TRUE : FALSE;
	}

	Bool readPcm(AudioPcmChunk &chunk, UnsignedInt maxFrames) override
	{
		chunk = {};
		if (!m_opened || m_failed || maxFrames == 0U || maxFrames > MAX_OUTPUT_FRAMES) {
			return FALSE;
		}
		while (chunk.frameCount < maxFrames) {
			if (m_sink.pendingFrames() != 0U) {
				m_sink.appendPending(maxFrames, chunk);
				continue;
			}
			if (m_eof) {
				break;
			}
			if (!decodeUntil(maxFrames - chunk.frameCount)) {
				m_failed = true;
				chunk = {};
				return FALSE;
			}
		}
		return chunk.frameCount != 0U ? TRUE : FALSE;
	}

private:
#if defined(_M_X64) && !defined(_M_ARM64EC)
	bool initializeWave(const WaveInfo &info)
	{
		// FFmpeg bf1b838f2a, pcm.c:ff_pcm_default_packet_size. Round
		// one tenth of a second down to a power of two, then clip only
		// the final packet. Sequence numbers depend on these boundaries.
		const int rate = static_cast<int>(info.sampleRate);
		const int packetFrames = rate == 22050 ? 2048 : rate == 44100 ? 4096 : 0;
		if (!packetFrames) return false;
		AVFrame *frame = av_frame_alloc();
		if (!frame) return false;
		frame->format = AV_SAMPLE_FMT_S16;
		frame->sample_rate = rate;
		frame->ch_layout.order = AV_CHANNEL_ORDER_UNSPEC;
		frame->ch_layout.nb_channels = info.channels;
		frame->nb_samples = packetFrames;
		// Keep one aligned FFmpeg buffer. The archive has neither guaranteed
		// alignment nor readable padding beyond its last sample.
		if (av_frame_get_buffer(frame, 0) < 0) {
			av_frame_free(&frame);
			return false;
		}
		m_frame = frame;
		m_wavePacketFrames = packetFrames;
		m_memoryInput.bytes = { m_bytes.data() + info.dataOffset, info.dataBytes };
		const auto duration = av_rescale_q(info.dataBytes / (2 * info.channels),
			AVRational{ 1, rate }, AV_TIME_BASE_Q);
		m_durationMS = static_cast<Real>(duration) / 1000.0f;
		m_decoder.reset(1, m_sink);
		m_opened = true;
#if defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
		++waveOpens;
#endif
		return true;
	}

	bool decodeWaveUntil(UnsignedInt requiredFrames)
	{
		const std::size_t align = 2 * m_frame->ch_layout.nb_channels;
		auto &input = m_memoryInput;
		while (m_sink.pendingFrames() < requiredFrames && !m_eof) {
#if defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
			if (interruptPacketRead()) return false;
#endif
			// As with av_read_frame, discover EOF on the next packet
			// request, then drain exactly once before reporting it.
			if (input.position == input.bytes.size()) {
				if (!m_decoder.drain(m_sink)) return false;
				m_eof = true;
				break;
			}
			const auto size = (std::min)(input.bytes.size() - input.position,
				align * m_wavePacketFrames);
			if (size % align || size > static_cast<std::size_t>(m_frame->linesize[0])) return false;
			m_frame->nb_samples = static_cast<int>(size / align);
			m_frame->pts = m_frame->best_effort_timestamp = input.position / align;
			std::memcpy(m_frame->data[0], input.bytes.data() + input.position, size);
			if (!m_decoder.convert(m_frame, 1, m_frame->sample_rate, m_sink)) return false;
			input.position += size;
		}
		return true;
	}
#endif

	bool initialize()
	{
		if (m_format == nullptr) {
			return false;
		}
		m_streamIndex = av_find_best_stream(m_format, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
		if (m_streamIndex < 0 || m_format->streams[m_streamIndex] == nullptr) {
			return false;
		}
		const AVStream *stream = m_format->streams[m_streamIndex];
		const AVCodecParameters *parameters = stream->codecpar;
		const AVCodec *codec = parameters == nullptr
			? nullptr : avcodec_find_decoder(parameters->codec_id);
		m_codecContext = codec == nullptr ? nullptr : avcodec_alloc_context3(codec);
		if (m_codecContext == nullptr || avcodec_parameters_to_context(m_codecContext, parameters) < 0
			|| avcodec_open2(m_codecContext, codec, nullptr) < 0) {
			return false;
		}
		m_packet = av_packet_alloc();
		m_frame = av_frame_alloc();
		if (m_packet == nullptr || m_frame == nullptr) {
			return false;
		}
		std::int64_t durationMicroseconds = 0;
		if (stream->duration != AV_NOPTS_VALUE && stream->time_base.den != 0) {
			durationMicroseconds = av_rescale_q(stream->duration,
				stream->time_base, AV_TIME_BASE_Q);
		} else if (m_format->duration != AV_NOPTS_VALUE) {
			durationMicroseconds = m_format->duration;
		}
		if (durationMicroseconds > 0) {
			m_durationMS = static_cast<Real>(durationMicroseconds) / 1000.0f;
		}
		m_decoder.reset(1, m_sink);
		m_opened = true;
		return true;
	}

	bool receiveFrames(UnsignedInt requiredFrames)
	{
		for (;;) {
			const int result = avcodec_receive_frame(m_codecContext, m_frame);
			if (result == AVERROR(EAGAIN)) {
				m_needReceive = false;
				if (m_flushSent) {
					m_decoderEof = true;
				}
				return true;
			}
			if (result == AVERROR_EOF) {
				m_needReceive = false;
				m_decoderEof = true;
				return true;
			}
			if (result < 0 || !m_decoder.convert(m_frame,
				m_format->streams[m_streamIndex]->time_base.num,
				m_format->streams[m_streamIndex]->time_base.den, m_sink)) {
				return false;
			}
			av_frame_unref(m_frame);
			if (m_sink.pendingFrames() >= requiredFrames) {
				return true;
			}
		}
	}

	bool decodeUntil(UnsignedInt requiredFrames)
	{
#if defined(_M_X64) && !defined(_M_ARM64EC)
		if (m_wavePacketFrames) return decodeWaveUntil(requiredFrames);
#endif
		while (m_sink.pendingFrames() < requiredFrames && !m_eof) {
			if (m_needReceive) {
				if (!receiveFrames(requiredFrames)) {
					return false;
				}
				if (m_sink.pendingFrames() >= requiredFrames) {
					return true;
				}
				if (m_decoderEof) {
					if (!m_decoder.drain(m_sink)) {
						return false;
					}
					m_eof = true;
					continue;
				}
			}
			if (m_packetReady) {
				const int result = avcodec_send_packet(m_codecContext, m_packet);
				if (result == AVERROR(EAGAIN)) {
					m_needReceive = true;
					continue;
				}
				if (result < 0) {
					return false;
				}
				av_packet_unref(m_packet);
				m_packetReady = false;
				m_needReceive = true;
				continue;
			}
			if (m_inputEof) {
				if (!m_flushSent) {
					const int result = avcodec_send_packet(m_codecContext, nullptr);
					if (result == AVERROR(EAGAIN)) {
						m_needReceive = true;
						continue;
					}
					if (result < 0) {
						return false;
					}
					m_flushSent = true;
					m_needReceive = true;
					continue;
				}
				m_needReceive = true;
				continue;
			}
			const int result = readFFmpegFrame(m_format, m_packet);
			if (result == AVERROR_EOF) {
				m_inputEof = true;
				continue;
			}
			if (result < 0) {
				m_failed = true;
				return false;
			}
			if (m_packet->stream_index != m_streamIndex) {
				av_packet_unref(m_packet);
				continue;
			}
			m_packetReady = true;
		}
		return true;
	}

	void close()
	{
		m_decoder.reset(0, m_sink);
		av_frame_free(&m_frame);
		av_packet_free(&m_packet);
		avcodec_free_context(&m_codecContext);
		if (m_avio != nullptr) {
			closeMemoryFFmpeg(m_format, m_avio);
		} else if (m_format != nullptr) {
			avformat_close_input(&m_format);
		}
		m_memoryInput = {};
#if defined(_M_X64) && !defined(_M_ARM64EC)
		m_wavePacketFrames = 0;
#endif
		m_owned = {};
		m_bytes.clear();
		m_streamIndex = -1;
		m_durationMS = 0.0f;
		m_opened = false;
		m_eof = false;
		m_failed = false;
		m_inputEof = false;
		m_flushSent = false;
		m_decoderEof = false;
		m_needReceive = false;
		m_packetReady = false;
	}

	std::vector<std::uint8_t> m_bytes;
	AudioVirtualFileSource::OwnedBytes m_owned;
	MemoryFFmpegInput m_memoryInput;
	AVFormatContext *m_format = nullptr;
	AVIOContext *m_avio = nullptr;
	AVCodecContext *m_codecContext = nullptr;
	AVPacket *m_packet = nullptr;
	AVFrame *m_frame = nullptr;
#if defined(_M_X64) && !defined(_M_ARM64EC)
	int m_wavePacketFrames = 0;
#endif
	int m_streamIndex = -1;
	Real m_durationMS = 0.0f;
	SequentialPcmSink m_sink;
	FFmpegAudioDecoder m_decoder { FFmpegAudioDecoder::MonoMix::UnityDuplicate };
	bool m_opened = false;
	bool m_eof = false;
	bool m_failed = false;
	bool m_inputEof = false;
	bool m_flushSent = false;
	bool m_decoderEof = false;
	bool m_needReceive = false;
	bool m_packetReady = false;
};

bool getFFmpegDuration(const std::string &path, Real &durationMS)
{
	AVFormatContext *format = nullptr;
	if (avformat_open_input(&format, path.c_str(), nullptr, nullptr) < 0 || format == nullptr) {
		return false;
	}
	const bool hasInfo = findAudioStreamInfo(format) >= 0;
	const int streamIndex = hasInfo
		? av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0) : -1;
	bool success = false;
	if (streamIndex >= 0 && format->streams[streamIndex] != nullptr) {
		const AVStream *stream = format->streams[streamIndex];
		if (stream->duration != AV_NOPTS_VALUE && stream->time_base.den != 0) {
			durationMS = static_cast<Real>(av_rescale_q(stream->duration,
				stream->time_base, AVRational { 1, 1000 }));
			success = durationMS >= 0.0f;
		} else if (format->duration != AV_NOPTS_VALUE) {
			durationMS = static_cast<Real>(format->duration) / 1000.0f;
			success = durationMS >= 0.0f;
		}
	}
	avformat_close_input(&format);
	return success;
}

bool getFFmpegDuration(const std::vector<std::uint8_t> &bytes, Real &durationMS)
{
	MemoryFFmpegInput input;
	AVFormatContext *format = nullptr;
	AVIOContext *avio = nullptr;
	if (!openMemoryFFmpeg(bytes, input, format, avio)) {
		closeMemoryFFmpeg(format, avio);
		return false;
	}
	const int streamIndex = av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
	bool success = false;
	if (streamIndex >= 0 && format->streams[streamIndex] != nullptr) {
		const AVStream *stream = format->streams[streamIndex];
		if (stream->duration != AV_NOPTS_VALUE && stream->time_base.den != 0) {
			durationMS = static_cast<Real>(av_rescale_q(stream->duration,
				stream->time_base, AVRational { 1, 1000 }));
			success = durationMS >= 0.0f;
		} else if (format->duration != AV_NOPTS_VALUE) {
			durationMS = static_cast<Real>(format->duration) / 1000.0f;
			success = durationMS >= 0.0f;
		}
	}
	closeMemoryFFmpeg(format, avio);
	return success;
}

bool decodeWithFFmpeg(const std::string &path, AudioPcmChunk &chunk,
	UnsignedInt maxFrames, UnsignedInt startFrame)
{
	chunk = {};
	if (maxFrames == 0 || maxFrames > MAX_OUTPUT_FRAMES) {
		return false;
	}
	AVFormatContext *format = nullptr;
	AVCodecContext *codecContext = nullptr;
	AVPacket *packet = nullptr;
	AVFrame *frame = nullptr;
	bool success = false;
	if (avformat_open_input(&format, path.c_str(), nullptr, nullptr) < 0 || format == nullptr
		|| findAudioStreamInfo(format) < 0) {
		avformat_close_input(&format);
		return false;
	}
	const int streamIndex = av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
	if (streamIndex < 0 || format->streams[streamIndex] == nullptr) {
		avformat_close_input(&format);
		return false;
	}
	const AVCodecParameters *parameters = format->streams[streamIndex]->codecpar;
	const AVCodec *codec = avcodec_find_decoder(parameters->codec_id);
	codecContext = codec == nullptr ? nullptr : avcodec_alloc_context3(codec);
	if (codecContext == nullptr || avcodec_parameters_to_context(codecContext, parameters) < 0
		|| avcodec_open2(codecContext, codec, nullptr) < 0) {
		avcodec_free_context(&codecContext);
		avformat_close_input(&format);
		return false;
	}
	packet = av_packet_alloc();
	frame = av_frame_alloc();
	if (packet == nullptr || frame == nullptr) {
		av_frame_free(&frame);
		av_packet_free(&packet);
		avcodec_free_context(&codecContext);
		avformat_close_input(&format);
		return false;
	}
	CapturePcmSink sink(startFrame, maxFrames);
	FFmpegAudioDecoder decoder(FFmpegAudioDecoder::MonoMix::UnityDuplicate);
	decoder.reset(1, sink);
	auto receiveFrames = [&]() {
		for (;;) {
			const int result = avcodec_receive_frame(codecContext, frame);
			if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) return true;
			if (result < 0) return false;
			if (!decoder.convert(frame, format->streams[streamIndex]->time_base.num,
				format->streams[streamIndex]->time_base.den, sink)) return false;
			av_frame_unref(frame);
			if (sink.isComplete()) return true;
		}
	};
	while (!sink.isComplete() && packet != nullptr) {
		const int readResult = readFFmpegFrame(format, packet);
		if (readResult == AVERROR_EOF) {
			break;
		}
		if (readResult < 0) {
			goto cleanup;
		}
		if (packet->stream_index == streamIndex) {
			if (avcodec_send_packet(codecContext, packet) < 0 || !receiveFrames()) {
				av_packet_unref(packet);
				goto cleanup;
			}
		}
		av_packet_unref(packet);
	}
	if (!sink.isComplete()) {
		if (avcodec_send_packet(codecContext, nullptr) < 0 || !receiveFrames()
			|| !decoder.drain(sink)) {
			goto cleanup;
		}
	}
	if (sink.hasData()) {
		chunk = sink.take();
		success = TRUE;
	}

cleanup:
	av_frame_free(&frame);
	av_packet_free(&packet);
	avcodec_free_context(&codecContext);
	avformat_close_input(&format);
	return success;
}

bool decodeWithFFmpeg(const std::vector<std::uint8_t> &bytes, AudioPcmChunk &chunk,
	UnsignedInt maxFrames, UnsignedInt startFrame)
{
	chunk = {};
	if (maxFrames == 0 || maxFrames > MAX_OUTPUT_FRAMES) {
		return false;
	}
	MemoryFFmpegInput input;
	AVFormatContext *format = nullptr;
	AVIOContext *avio = nullptr;
	if (!openMemoryFFmpeg(bytes, input, format, avio)) {
		closeMemoryFFmpeg(format, avio);
		return false;
	}
	AVCodecContext *codecContext = nullptr;
	AVPacket *packet = nullptr;
	AVFrame *frame = nullptr;
	const AVCodecParameters *parameters = nullptr;
	const AVCodec *codec = nullptr;
	bool success = false;
	const int streamIndex = av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
	if (streamIndex < 0 || format->streams[streamIndex] == nullptr) {
		goto cleanup;
	}
	parameters = format->streams[streamIndex]->codecpar;
	codec = avcodec_find_decoder(parameters->codec_id);
	codecContext = codec == nullptr ? nullptr : avcodec_alloc_context3(codec);
	if (codecContext == nullptr || avcodec_parameters_to_context(codecContext, parameters) < 0
		|| avcodec_open2(codecContext, codec, nullptr) < 0) {
		goto cleanup;
	}
	packet = av_packet_alloc();
	frame = av_frame_alloc();
	if (packet == nullptr || frame == nullptr) {
		goto cleanup;
	}
	{
		CapturePcmSink sink(startFrame, maxFrames);
		FFmpegAudioDecoder decoder(FFmpegAudioDecoder::MonoMix::UnityDuplicate);
		decoder.reset(1, sink);
		auto receiveFrames = [&]() {
			for (;;) {
				const int result = avcodec_receive_frame(codecContext, frame);
				if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) return true;
				if (result < 0) return false;
				if (!decoder.convert(frame, format->streams[streamIndex]->time_base.num,
					format->streams[streamIndex]->time_base.den, sink)) return false;
				av_frame_unref(frame);
				if (sink.isComplete()) return true;
			}
		};
		while (!sink.isComplete()) {
			const int readResult = readFFmpegFrame(format, packet);
			if (readResult == AVERROR_EOF) {
				break;
			}
			if (readResult < 0) {
				goto cleanup;
			}
			if (packet->stream_index == streamIndex) {
				if (avcodec_send_packet(codecContext, packet) < 0 || !receiveFrames()) {
					av_packet_unref(packet);
					goto cleanup;
				}
			}
			av_packet_unref(packet);
		}
		if (!sink.isComplete()) {
			if (avcodec_send_packet(codecContext, nullptr) < 0 || !receiveFrames()
				|| !decoder.drain(sink)) {
				goto cleanup;
			}
		}
		if (sink.hasData()) {
			chunk = sink.take();
			success = TRUE;
		}
	}

cleanup:
	av_frame_free(&frame);
	av_packet_free(&packet);
	avcodec_free_context(&codecContext);
	closeMemoryFFmpeg(format, avio);
	return success;
}
#endif
}

#if defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK) && defined(RTS_HAS_FFMPEG)
namespace NativeAudioAssetSourceTestHook
{
#if defined(_WIN64)
bool supportsPcmProbeLimit() { return knownWaveProbeRules(); }
unsigned limitedPcmProbes() { return limitedProbes; }
#if defined(_M_X64) && !defined(_M_ARM64EC)
bool supportsFastWave() { return knownWaveRuntime(); }
unsigned fastWaveOpens() { return waveOpens; }
#endif
#endif
void failFFmpegReadFrameAfter(UnsignedInt successfulReads)
{
	g_ffmpegReadFrameFailureAfter = successfulReads;
	g_ffmpegReadFrameSuccesses = 0;
}

void clearFFmpegReadFrameFailure()
{
	g_ffmpegReadFrameFailureAfter = (std::numeric_limits<UnsignedInt>::max)();
	g_ffmpegReadFrameSuccesses = 0;
}
}
#endif

#if defined(_WIN64)
namespace
{
bool fastSampleChecksEnabled()
{
	wchar_t value[2];
	return GetEnvironmentVariableW(L"RTS_AUDIO_ASSET_FAST", value, 2) == 1 && value[0] == L'1';
}
bool rootGuardEnabled()
{
	return rts::performance::Enabled(L"RTS_AUDIO_ROOT_GUARD");
}
bool recycleSamplesEnabled()
{
	return rts::performance::Enabled(L"RTS_AUDIO_RECYCLE");
}
bool submitSamplesEnabled()
{
	return rts::performance::Enabled(L"RTS_AUDIO_SUBMIT");
}
#if defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
thread_local unsigned verifiedPrefixes = 0;
thread_local unsigned reusedPrefixes = 0;
thread_local unsigned archiveHits = 0;
thread_local unsigned looseHits = 0;
thread_local unsigned guardedHits = 0;
thread_local unsigned guardLookups = 0;
std::atomic<unsigned> guardHandles{0};
#endif

// A notification does not report a rename/replacement of the directory
// being watched. Watch each existing parent, starting at the drive root,
// before testing the next name. No threads or asynchronous callbacks.
class MissingAudioRoot
{
public:
	MissingAudioRoot() = default;
	MissingAudioRoot(const MissingAudioRoot &) = delete;
	MissingAudioRoot &operator=(const MissingAudioRoot &) = delete;
	~MissingAudioRoot() { clear(); }

	void clear() noexcept
	{
		while (count) {
#if defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
			if (FindCloseChangeNotification(handles[--count])) --guardHandles;
#else
			FindCloseChangeNotification(handles[--count]);
#endif
		}
		missing = false;
		verifiedPrefix = false;
	}

	// Only admit a prefix after a full resolution gave exactly the expected
	// absolute spelling. All descendants below the missing root are lexical.
	void rememberPrefix(const std::wstring &name, const std::string &resolved)
	{
		if (verifiedPrefix || !missing || (std::filesystem::path(directory) / name).string() != resolved) return;
		verifiedPrefix = true;
#if defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
		++verifiedPrefixes;
#endif
	}

	bool reusePrefix(const std::wstring &name, std::string &resolved)
	{
		// confirms() may have rearmed the watches for a different directory
		// or drive mapping. A new watch chain needs its own full resolution.
		if (!verifiedPrefix || !confirms(name, true)) return false;
		resolved = (std::filesystem::path(directory) / name).string();
#if defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
		++reusedPrefixes;
#endif
		return true;
	}

	bool confirms(const std::wstring &name, bool requireVerifiedPrefix = false) noexcept
	{
#if defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
		++guardLookups;
#endif
		wchar_t cwd[MAX_PATH], device[MAX_PATH];
		const DWORD length = GetCurrentDirectoryW(MAX_PATH, cwd);
		if (length <= 3 || length >= MAX_PATH || length + 1 + name.size() >= MAX_PATH
			|| cwd[1] != L':' || cwd[2] != L'\\') {
			clear();
			return false;
		}
		const wchar_t drive[] = { cwd[0], L':', 0 };
		// A current-directory string cannot distinguish a remapped drive.
		if (!QueryDosDeviceW(drive, device, MAX_PATH)) {
			clear();
			return false;
		}
		if (count && std::wcscmp(directory, cwd) == 0 && std::wcscmp(mapping, device) == 0) {
			const DWORD status = WaitForMultipleObjects(count, handles, FALSE, 0);
			if (status == WAIT_TIMEOUT) {
				return missing && (!requireVerifiedPrefix || verifiedPrefix) &&
					GetCurrentDirectoryW(MAX_PATH, cwd) == length &&
					std::wcscmp(directory, cwd) == 0;
			}
			if (status >= count) {
				clear();
				return false;
			}
		}
		// A signalled handle may now refer to a displaced directory. Close
		// the entire chain and arm fresh watches before rescanning. Never
		// issue FindNextChangeNotification after a zero-timeout wait.
		clear();
		if (!arm(cwd, length, device, name) ||
			GetCurrentDirectoryW(MAX_PATH, cwd) != length || std::wcscmp(directory, cwd) != 0 ||
			!QueryDosDeviceW(drive, device, MAX_PATH) || std::wcscmp(mapping, device) != 0 ||
			WaitForMultipleObjects(count, handles, FALSE, 0) != WAIT_TIMEOUT) {
			clear();
			return false;
		}
		return missing && !requireVerifiedPrefix;
	}

private:
	bool arm(const wchar_t *cwd, DWORD length, const wchar_t *device, const std::wstring &name) noexcept
	{
		constexpr std::wstring_view local = L"\\Device\\HarddiskVolume";
		const std::wstring_view target(device);
		// The ordinary resolver converts the resulting path back to narrow
		// text. Do not assume the same mapping for unusual or short names.
		for (DWORD i = 3; i < length; ++i)
			if (cwd[i] < L' ' || cwd[i] >= L'~' ||
				((cwd[i] == L'.' || cwd[i] == L' ') && (i + 1 == length || cwd[i+1] == L'\\')))
				return false;
		if (target.size() <= local.size() || target.substr(0, local.size()) != local ||
			target.find_first_not_of(L"0123456789", local.size()) != std::wstring_view::npos)
			return false;
		const wchar_t drive[] = { cwd[0], L':', L'\\', 0 };
		wchar_t fileSystem[32];
		if (GetDriveTypeW(drive) != DRIVE_FIXED ||
			!GetVolumeInformationW(drive, nullptr, 0, nullptr, nullptr, nullptr, fileSystem, 32) ||
			std::wcscmp(fileSystem, L"NTFS") != 0) return false;
		std::copy_n(cwd, length + 1, directory);
		std::copy_n(device, target.size() + 1, mapping);

		// The cache belongs to a single source. Only the exact spelling
		// of its relative Data\Audio root is eligible, even on NTFS.
		wchar_t path[MAX_PATH];
		std::copy_n(cwd, length, path);
		path[length] = L'\\';
		constexpr std::size_t rootLength = sizeof(L"Data\\Audio") / sizeof(wchar_t) - 1;
		std::copy_n(name.data(), rootLength, path + length + 1);
		const std::size_t last = length + 1 + rootLength;
		path[last] = 0;
		for (std::size_t end = 3; ; ) {
			const wchar_t saved = path[end];
			path[end] = 0;
			const DWORD attributes = GetFileAttributesW(path);
			if (attributes == INVALID_FILE_ATTRIBUTES) {
				// Only a missing direct child of a watched, ordinary parent.
				missing = end > length && GetLastError() == ERROR_FILE_NOT_FOUND;
				return missing;
			}
			if (end == last || !(attributes & FILE_ATTRIBUTE_DIRECTORY) ||
				(attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return end > length;
			if (count == MAX_WATCHES) return false;
			const DWORD filter = FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_ATTRIBUTES |
				FILE_NOTIFY_CHANGE_SECURITY | (end >= length ? FILE_NOTIFY_CHANGE_FILE_NAME : 0);
			HANDLE handle = FindFirstChangeNotificationW(path, FALSE, filter);
			if (handle == INVALID_HANDLE_VALUE) return false;
			handles[count++] = handle;
#if defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
			++guardHandles;
#endif
			path[end] = saved;
			do { ++end; } while (end < last && path[end] != L'\\');
		}
	}

	static constexpr DWORD MAX_WATCHES = 16;
	HANDLE handles[MAX_WATCHES] {};
	DWORD count = 0;
	bool missing = false;
	bool verifiedPrefix = false;
	wchar_t directory[MAX_PATH] {}, mapping[MAX_PATH] {};
};
}
#if defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
unsigned NativeAudioAssetSourceTestHook::fastArchiveHits() { return archiveHits; }
unsigned NativeAudioAssetSourceTestHook::fastLooseHits() { return looseHits; }
unsigned NativeAudioAssetSourceTestHook::rootGuardHits() { return guardedHits; }
unsigned NativeAudioAssetSourceTestHook::rootGuardLookups() { return guardLookups; }
unsigned NativeAudioAssetSourceTestHook::rootGuardHandles() { return guardHandles.load(); }
unsigned NativeAudioAssetSourceTestHook::verifiedArchivePrefixes() { return verifiedPrefixes; }
unsigned NativeAudioAssetSourceTestHook::reusedArchivePrefixes() { return reusedPrefixes; }
#endif

// Keep the joined *logical* name, never a cached answer about the filesystem.
// Only resolvePath can admit an asset. A verified missing-root prefix
// can be used for virtual files only, never for a loose open.
struct FileAudioAssetSource::SamplePathProbe
{
	std::wstring name;
	std::size_t first = 0;
	bool ordinaryRoot = false;
	bool reusedPrefix = false;

	static bool ordinaryComponent(std::wstring_view part)
	{
		// Leave DOS device names, stream syntax and non-ASCII spellings
		// to the normal resolver. Dots and spaces at the end were rejected
		// by prepare(), including "." and "..".
		if (part.find_first_not_of(L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-. ()")
			!= std::wstring_view::npos) return false;
		const auto stem = part.substr(0, part.find(L'.'));
		if (stem.empty() || stem.back() == L' ') return false;
		const auto prefix = [&](const wchar_t *word) {
			return CompareStringOrdinal(stem.data(), 3, word, 3, TRUE) == CSTR_EQUAL;
		};
		if (stem.size() == 3 && (prefix(L"CON") || prefix(L"NUL") || prefix(L"AUX") || prefix(L"PRN")))
			return false;
		return stem.size() != 4 || (!prefix(L"COM") && !prefix(L"LPT"));
	}

	void prepare(std::filesystem::path path, std::filesystem::path root)
	{
		path.make_preferred();
		root.make_preferred();
		const auto &text = path.native();
		if (text.empty() || text.size() >= MAX_PATH || text.back() == L'\\'
			|| path.has_root_path() != path.is_absolute()
			|| (path.is_absolute() && (text.size() < 3 || text[1] != L':'))) return;
		// Root-relative joins must keep the caller's actual prefix. Unusual
		// syntax, device paths and lexical traversal use the ordinary resolver.
		if (!root.empty() && (text.size() <= root.native().size()
			|| text[root.native().size()] != L'\\'
			|| CompareStringOrdinal(text.c_str(), static_cast<int>(root.native().size()),
				root.c_str(), static_cast<int>(root.native().size()), TRUE) != CSTR_EQUAL)) return;
		constexpr std::wstring_view expected = L"Data\\Audio";
		bool ordinary = root.native().size() == expected.size() &&
			CompareStringOrdinal(root.c_str(), -1, expected.data(), -1, TRUE) == CSTR_EQUAL &&
			text.compare(0, expected.size(), root.native()) == 0 &&
			text.find(L"\\\\") == std::wstring::npos;
		for (const auto &part : path.relative_path()) {
			const auto &component = part.native();
			if (component.empty() || component.back() == L'.' || component.back() == L' '
				|| component.find_first_of(L":*?\"<>|") != std::wstring::npos) return;
			ordinary = ordinary && ordinaryComponent(component);
		}
		// Check the configured root and every directory below it, never
		// following a newly introduced link. Missing Data\Audio costs one
		// query even if the Data directory itself already exists.
		if (!root.empty()) first = root.native().size();
		else if (path.is_absolute()) first = text.size();
		name = text;
		ordinaryRoot = ordinary;
	}

	bool confirms(bool loose, std::uintmax_t size, std::filesystem::file_time_type time) const
	{
		if (name.empty()) return false;
		auto absent = [loose]() {
			const DWORD error = GetLastError();
			return !loose && (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND);
		};
		wchar_t prefix[MAX_PATH];
		for (auto end = name.find(L'\\', first); end != std::wstring::npos;
			end = name.find(L'\\', end + 1)) {
			std::copy_n(name.data(), end, prefix);
			prefix[end] = 0;
			const DWORD attributes = GetFileAttributesW(prefix);
			if (attributes == INVALID_FILE_ATTRIBUTES) return absent();
			if (!(attributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
				return false;
		}
		WIN32_FILE_ATTRIBUTE_DATA data;
		if (!GetFileAttributesExW(name.c_str(), GetFileExInfoStandard, &data)) return absent();
		if (!loose || (data.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)))
			return false;
		// MSVC's file_clock uses the same 100-ns ticks and epoch as FILETIME.
		// A mismatch always falls back to the original filesystem comparison.
		const auto combine = [](DWORD high, DWORD low) { return (std::uint64_t(high) << 32) | low; };
		return combine(data.nFileSizeHigh, data.nFileSizeLow) == size
			&& combine(data.ftLastWriteTime.dwHighDateTime, data.ftLastWriteTime.dwLowDateTime)
				== static_cast<std::uint64_t>(time.time_since_epoch().count());
	}
};
#endif

struct FileAudioAssetSource::SamplePcmCache
{
	static constexpr std::size_t MAX_ENTRIES = 256;
	struct Budget
	{
		std::size_t limit = 0;
		std::size_t bytesInUse = 0;
	};
	struct Pcm
	{
		Pcm(AudioPcmChunk &&value, std::shared_ptr<Budget> owner, std::size_t charge) :
			chunk(std::move(value)), budget(std::move(owner)), chargedBytes(charge)
		{
			budget->bytesInUse += chargedBytes;
		}
		~Pcm() { budget->bytesInUse -= chargedBytes; }
		AudioPcmChunk chunk;
		std::shared_ptr<Budget> budget;
		const std::size_t chargedBytes;
#if defined(_WIN64)
		using Blocks = std::vector<AudioPcmChunk::Block>;
		std::unique_ptr<Blocks> blocks;
#endif
	};
	class Stream final : public AudioPcmStream
	{
	public:
		explicit Stream(std::shared_ptr<const Pcm> pcm) : m_pcm(std::move(pcm)) {}
		UnsignedInt sampleRate() const override { return m_pcm->chunk.sampleRate; }
		Real durationMS() const override
		{
			return static_cast<Real>(m_pcm->chunk.frameCount) * 1000.0f / sampleRate();
		}
		Bool isEnded() const override { return m_nextFrame == m_pcm->chunk.frameCount; }
		Bool readPcm(AudioPcmChunk &chunk, UnsignedInt maxFrames) override
		{
			return read(chunk, maxFrames, false);
		}
#if defined(_WIN64)
		Bool readForPlayback(AudioPcmChunk &chunk, UnsignedInt maxFrames) override
		{
			return read(chunk, maxFrames, true);
		}
#endif
	private:
		Bool read(AudioPcmChunk &chunk, UnsignedInt maxFrames, bool playback)
		{
			chunk = {};
			if (maxFrames == 0 || isEnded()) return FALSE;
			const AudioPcmChunk &source = m_pcm->chunk;
			chunk.sampleRate = source.sampleRate;
			chunk.channels = source.channels;
			chunk.sourceChannels = source.sourceChannels;
			chunk.format = source.format;
			chunk.frameCount = (std::min)({ maxFrames, MAX_OUTPUT_FRAMES,
				source.frameCount - m_nextFrame });
			chunk.startSample = m_nextFrame;
			const std::size_t begin = static_cast<std::size_t>(m_nextFrame) * OUTPUT_BYTES_PER_FRAME;
			const std::size_t end = begin + static_cast<std::size_t>(chunk.frameCount)
				* OUTPUT_BYTES_PER_FRAME;
#if defined(_WIN64)
			if (m_pcm->blocks) {
				std::size_t skip = begin, left = end - begin;
				for (const auto &block : *m_pcm->blocks) {
					if (skip >= block.size()) {
						skip -= block.size();
						continue;
					}
					// Never pin a larger allocation than the bytes reserved
					// by the voice. Partial and cross-block reads copy as usual.
					if (playback && skip == 0 && left == block.size() && chunk.data.empty()
						&& block.size() == block.capacity()) {
						chunk.cached = block;
						left = 0;
						break;
					}
					const auto count = (std::min)(left, block.size() - skip);
					if (chunk.data.empty()) chunk.data.reserve(left);
					chunk.data.insert(chunk.data.end(), block.bytes() + skip, block.bytes() + skip + count);
					skip = 0;
					left -= count;
					if (!left) break;
				}
				if (left) {
					chunk = {};
					return FALSE;
				}
			} else
#else
			(void)playback;
#endif
			{
				chunk.data.assign(source.data.begin() + begin, source.data.begin() + end);
			}
			m_nextFrame += chunk.frameCount;
			return TRUE;
		}
		std::shared_ptr<const Pcm> m_pcm;
		UnsignedInt m_nextFrame = 0;
	};
	struct Entry
	{
		std::string fileName;
		std::string path;
		bool loose = false;
		std::uintmax_t fileSize = 0;
		std::filesystem::file_time_type writeTime {};
#if defined(_WIN64)
		SamplePathProbe probe;
#endif
		std::shared_ptr<const Pcm> pcm;
	};
#if defined(_WIN64)
	const bool guarded = rootGuardEnabled();
	const bool fast = !guarded && fastSampleChecksEnabled();
	const bool recycle = recycleSamplesEnabled();
	const bool submit = guarded && submitSamplesEnabled();
	MissingAudioRoot rootGuard;
#endif
	bool stillCurrent(const Entry &entry, const FileAudioAssetSource &source, const AsciiString &name)
	{
		const std::string *path = &entry.path;
#if defined(_WIN64)
		std::string resolved;
		if (fast || guarded) {
			if (guarded && !entry.loose && entry.probe.ordinaryRoot && rootGuard.confirms(entry.probe.name)) {
#if defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
				++guardedHits;
#endif
				return true;
			}
			if (fast && entry.probe.confirms(entry.loose, entry.fileSize, entry.writeTime)) {
#if defined(RTS_NATIVE_AUDIO_ASSET_SOURCE_TEST_HOOK)
				if (entry.loose) ++looseHits;
				else ++archiveHits;
#endif
				return true;
			}
			// The name may now resolve through a different link or to a new
			// loose override. Redo containment before testing the live target.
			resolved = source.resolvePath(name);
			if (resolved.empty() || (entry.loose && resolved != entry.path)) return false;
			path = &resolved;
		}
#else
		(void)source;
		(void)name;
#endif
		std::error_code error;
		if (!entry.loose) return !std::filesystem::exists(*path, error) && !error;
		const auto size = std::filesystem::file_size(*path, error);
		if (error || size != entry.fileSize) return false;
		const auto time = std::filesystem::last_write_time(*path, error);
		return !error && time == entry.writeTime;
	}
	std::shared_ptr<Budget> budget = std::make_shared<Budget>();
	std::list<Entry> entries;

	bool makeRoom(std::size_t bytes)
	{
		for (auto it = entries.end(); it != entries.begin()
			&& (budget->bytesInUse > budget->limit
				|| bytes > budget->limit - budget->bytesInUse
				|| entries.size() >= MAX_ENTRIES);) {
			--it;
			if (it->pcm.use_count() == 1) it = entries.erase(it);
		}
		return budget->bytesInUse <= budget->limit
			&& bytes <= budget->limit - budget->bytesInUse && entries.size() < MAX_ENTRIES;
	}
};

FileAudioAssetSource::FileAudioAssetSource() = default;

FileAudioAssetSource::~FileAudioAssetSource() = default;

void FileAudioAssetSource::setSamplePcmCacheBudget(std::size_t bytes) noexcept
{
	if (m_samplePcmCache == nullptr && bytes != 0) {
		try {
			m_samplePcmCache = std::make_unique<SamplePcmCache>();
		// Intentional catch-all at optional cache construction: product
		// GameMemory may throw legacy ERROR_OUT_OF_MEMORY instead of std::bad_alloc.
		} catch (...) {
			return;
		}
	}
	if (m_samplePcmCache != nullptr) {
		m_samplePcmCache->budget->limit = bytes;
		invalidateSamplePcmCache();
	}
}

void FileAudioAssetSource::invalidateSamplePcmCache() noexcept
{
#if defined(_M_X64) && !defined(_M_ARM64EC)
	m_primed.clear();
#endif
	if (m_samplePcmCache != nullptr) {
#if defined(_WIN64)
		m_samplePcmCache->rootGuard.clear();
#endif
		m_samplePcmCache->entries.clear();
	}
	// Streams still playing hold the old immutable PCM and its budget charge.
}

FileAudioAssetSource::FileAudioAssetSource(const AsciiString &rootDirectory) :
	m_rootDirectory(rootDirectory.isEmpty() ? std::string() : rootDirectory.str())
{
}

FileAudioAssetSource::FileAudioAssetSource(const AsciiString &rootDirectory,
	AudioVirtualFileSource *virtualSource) :
	m_rootDirectory(rootDirectory.isEmpty() ? std::string() : rootDirectory.str()),
	m_virtualSource(virtualSource)
{
}

Bool FileAudioAssetSource::readVirtualFile(const AsciiString &fileName,
	std::vector<std::uint8_t> &bytes, std::string &identity,
	AudioVirtualFileSource::OwnedBytes *owned) const
{
	rts::frame_timing::Scope timing(rts::frame_timing::AudioVirtualRead);
	rts::producer_cpu::Scope reader(rts::producer_cpu::AudioVirtualRead);
	bytes.clear();
	identity.clear();
	if (owned) *owned = {};
	if (m_virtualSource == nullptr) return FALSE;
	const Bool read = owned ? m_virtualSource->readStreamFile(fileName, bytes, identity, *owned)
		: m_virtualSource->readFile(fileName, bytes, identity);
	const bool transferred = owned && owned->data;
	const auto size = transferred ? owned->size : bytes.size();
	if (!read || (transferred && !bytes.empty()) || size == 0
		|| size > 64U * 1024U * 1024U || identity.empty()) {
		if (owned) *owned = {};
		bytes.clear();
		identity.clear();
		return FALSE;
	}
	rememberVirtualIdentity(fileName, identity);
	return TRUE;
}

const void *FileAudioAssetSource::findVirtualIdentity(const AsciiString &fileName) const
{
	for (const VirtualIdentity &entry : m_virtualIdentities) {
		if (entry.fileName == fileName) {
			return &entry.identity;
		}
	}
	return nullptr;
}

const void *FileAudioAssetSource::rememberVirtualIdentity(const AsciiString &fileName,
	const std::string &identity) const
{
	for (VirtualIdentity &entry : m_virtualIdentities) {
		if (entry.fileName == fileName && entry.identity == identity) {
			return &entry.identity;
		}
	}
	// Keep older identities alive so an opaque pointer already returned to a
	// caller never changes meaning when a virtual source generation changes.
	m_virtualIdentities.push_front(VirtualIdentity { fileName, identity });
	return &m_virtualIdentities.front().identity;
}

std::string FileAudioAssetSource::resolvePath(const AsciiString &fileName, SamplePathProbe *probe) const
{
	rts::frame_timing::Scope timing(rts::frame_timing::AudioAssetResolve);
	try {
		std::filesystem::path path(fileName.str() == nullptr ? "" : fileName.str());
		const bool hasRoot = !m_rootDirectory.empty();
		std::filesystem::path root;
		if (hasRoot) {
			if (path.is_absolute()) {
				return std::string();
			}
			root = std::filesystem::path(m_rootDirectory);
			std::filesystem::path::const_iterator first = path.begin();
			// Generated event names can already carry the entire relative
			// audio root (e.g. Data\Audio), or just its final component.
			// Match whole components and still verify canonical containment.
			const bool prefixed = root.is_relative() && root.has_parent_path() && isPathWithinRoot(root, path);
			if (!prefixed) {
				if (first != path.end() && root.has_filename() && pathComponentEqualsIgnoreCase(root.filename(), *first)) {
					path = root.parent_path() / path;
				} else {
					path = root / path;
				}
			}
		}
#if defined(_WIN64)
		if (probe) {
			probe->prepare(path, root);
			if (probe->ordinaryRoot && m_samplePcmCache && m_samplePcmCache->submit) {
				std::string resolved;
				if (m_samplePcmCache->rootGuard.reusePrefix(probe->name, resolved)) {
					probe->reusedPrefix = true;
					return resolved;
				}
			}
		}
#else
		(void)probe;
#endif
		std::error_code error;
		path = std::filesystem::weakly_canonical(path, error);
		if (error) {
			error.clear();
			path = std::filesystem::absolute(path, error);
		}
		if (error) {
			return std::string();
		}
		path = path.lexically_normal();

		if (hasRoot) {
			std::error_code rootError;
			root = std::filesystem::weakly_canonical(root, rootError);
			if (rootError) {
				rootError.clear();
				root = std::filesystem::absolute(root, rootError);
			}
			if (rootError || !isPathWithinRoot(root.lexically_normal(), path)) {
				return std::string();
			}
		}
		return path.string();
	} catch (...) {
		return std::string();
	}
}

Bool FileAudioAssetSource::getDurationMS(const AsciiString &fileName, Real &durationMS) const
{
	durationMS = 0.0f;
	const std::string path = resolvePath(fileName);
	if (path.empty()) {
		return FALSE;
	}
	std::error_code error;
	const bool looseExists = std::filesystem::exists(path, error) && !error;
	WaveInfo info;
	if (readWaveInfo(path, info)) {
		const std::uint64_t frames = info.dataBytes
			/ (static_cast<std::uint64_t>(info.channels) * sizeof(std::int16_t));
		durationMS = static_cast<Real>(frames) * 1000.0f / static_cast<Real>(info.sampleRate);
		return TRUE;
	}
	if (!looseExists) {
		std::vector<std::uint8_t> bytes;
		std::string identity;
		if (readVirtualFile(fileName, bytes, identity)) {
			if (readWaveInfo(bytes, info)) {
				const std::uint64_t frames = info.dataBytes
					/ (static_cast<std::uint64_t>(info.channels) * sizeof(std::int16_t));
				durationMS = static_cast<Real>(frames) * 1000.0f
					/ static_cast<Real>(info.sampleRate);
				return TRUE;
			}
#if defined(RTS_HAS_FFMPEG)
			if (getFFmpegDuration(bytes, durationMS)) {
				return TRUE;
			}
#endif
		}
	}
#if defined(RTS_HAS_FFMPEG)
	return getFFmpegDuration(path, durationMS) ? TRUE : FALSE;
#else
	return FALSE;
#endif
}

Bool FileAudioAssetSource::decodePcm(const AsciiString &fileName, AudioPcmChunk &chunk,
	UnsignedInt maxFrames) const
{
	return decodePcmAt(fileName, chunk, maxFrames, 0);
}

Bool FileAudioAssetSource::openPcmStream(const AsciiString &fileName,
	std::unique_ptr<AudioPcmStream> &stream) const
{
	return openStream(fileName, stream, false);
}

Bool FileAudioAssetSource::openStream(const AsciiString &fileName,
	std::unique_ptr<AudioPcmStream> &stream, bool sample) const
{
	rts::frame_timing::Scope timing(rts::frame_timing::AudioStreamOpen);
	stream.reset();
	const std::string path = resolvePath(fileName);
	if (path.empty()) {
		return FALSE;
	}
	std::error_code error;
	const bool looseExists = std::filesystem::exists(path, error) && !error;
#if defined(RTS_HAS_FFMPEG)
	if (looseExists) {
		rts::producer_cpu::Scope open(rts::producer_cpu::AudioDecoderOpen);
		std::unique_ptr<FFmpegPcmStream> decoder = std::make_unique<FFmpegPcmStream>();
		if (decoder->openPath(path)) {
			stream = std::move(decoder);
			return TRUE;
		}
		return FALSE;
	}
#else
	(void)looseExists;
#endif
	return openVirtualStream(fileName, stream, sample);
}

#if defined(_M_X64) && !defined(_M_ARM64EC)
bool FileAudioAssetSource::primeVirtualStream(const AsciiString &fileName) noexcept
{
#if defined(RTS_HAS_FFMPEG)
	// All work stays on the manager thread during map loading. Decoder
	// internals are private to at most four streams, with no worker, wait
	// or callback touching the filesystem, allocator or playback service.
	if (!m_virtualSource || fileName.isEmpty() || m_primed.size() >= 4) return false;
	for (const auto &entry : m_primed)
		if (entry.name == fileName.str()) return false;
	const unsigned saved = _mm_getcsr();
	if ((saved & _MM_MASK_MASK) != _MM_MASK_MASK) return false;
	struct Restore { unsigned state; ~Restore() { _mm_setcsr(state); } } restore{saved};
	try {
		const std::string path = resolvePath(fileName);
		std::error_code error;
		if (path.empty() || std::filesystem::exists(path, error) || error) return false;
		rts::producer_cpu::AssetScope timing(rts::producer_cpu::AudioPrime, fileName.str());
		std::vector<std::uint8_t> bytes;
		AudioVirtualFileSource::OwnedBytes owned;
		std::string identity;
		// Do not publish file-close identities before the real playback open.
		if (!m_virtualSource->readStreamFile(fileName, bytes, identity, owned)
			|| identity.empty() || (owned.data && !bytes.empty())) return false;
		const auto size = owned.data ? owned.size : bytes.size();
		if (!size || size > 8U * 1024U * 1024U) return false;
		auto decoder = std::make_unique<FFmpegPcmStream>();
		if (!decoder->openBytes(std::move(bytes), std::move(owned), false) || !decoder->prime())
			return false;
		m_primed.push_back({fileName.str(), std::move(identity), saved & ~_MM_EXCEPT_MASK,
			std::move(decoder)});
		return true;
	} catch (...) {
		// Optional only, including the title allocator's non-standard OOM.
		return false;
	}
#else
	(void)fileName;
	return false;
#endif
}
#endif

Bool FileAudioAssetSource::openVirtualStream(const AsciiString &fileName,
	std::unique_ptr<AudioPcmStream> &stream, bool sample) const
{
#if defined(RTS_HAS_FFMPEG)
	std::vector<std::uint8_t> bytes;
	AudioVirtualFileSource::OwnedBytes owned;
	std::string identity;
	if (readVirtualFile(fileName, bytes, identity, sample ? nullptr : &owned)) {
#if defined(_M_X64) && !defined(_M_ARM64EC)
		if (!sample) {
			for (auto it = m_primed.begin(); it != m_primed.end(); ++it) {
				if (it->name != fileName.str()) continue;
				// An archive identity may be just a name. Validate the actual
				// winning bytes, then retire even a stale candidate once.
				std::span<const std::uint8_t> input = bytes;
				if (owned.data) input = {reinterpret_cast<const std::uint8_t *>(owned.data.get()), owned.size};
				const bool match = it->identity == identity && it->controls == (_mm_getcsr() & ~_MM_EXCEPT_MASK)
					&& static_cast<const FFmpegPcmStream &>(*it->decoder).matches(input);
				if (match) stream = std::move(it->decoder);
				m_primed.erase(it);
				if (match) {
					rts::producer_cpu::Scope hit(rts::producer_cpu::AudioPrimeHit);
					return TRUE;
				}
				break;
			}
		}
#endif
		rts::producer_cpu::Scope open(rts::producer_cpu::AudioDecoderOpen);
		std::unique_ptr<FFmpegPcmStream> decoder = std::make_unique<FFmpegPcmStream>();
		if (decoder->openBytes(std::move(bytes), std::move(owned), sample)) {
			stream = std::move(decoder);
			return TRUE;
		}
	}
#else
	(void)fileName;
	(void)stream;
	(void)sample;
#endif
	return FALSE;
}

Bool FileAudioAssetSource::openPcmSampleStream(const AsciiString &fileName,
	std::unique_ptr<AudioPcmStream> &stream) const
{
	stream.reset();
	auto openUncached = [&]() -> Bool {
		rts::frame_timing::Scope timing(rts::frame_timing::AudioSampleFallback);
		stream.reset();
		try {
			return openStream(fileName, stream, true);
		// Keep the existing uncached fallback for either standard or legacy
		// product allocation failure without coupling this target to GameMemory.
		} catch (...) {
			stream.reset();
			return FALSE;
		}
	};
	if (m_samplePcmCache == nullptr || m_samplePcmCache->budget->limit == 0) {
		return openUncached();
	}
	try {
		SamplePcmCache &cache = *m_samplePcmCache;
		const std::string_view key = fileName.str() == nullptr ? "" : fileName.str();
		rts::frame_timing::Scope lookupTiming(rts::frame_timing::AudioSampleLookup);
		for (auto it = cache.entries.begin(); it != cache.entries.end(); ++it) {
			if (it->fileName != key) continue;
			if (cache.stillCurrent(*it, *this, fileName)) {
				lookupTiming.finish();
				// Fresh-entry branch invocations; allocation may still fail.
				rts::frame_timing::Scope hitTiming(rts::frame_timing::AudioSampleHit);
				stream = std::make_unique<SamplePcmCache::Stream>(it->pcm);
				cache.entries.splice(cache.entries.begin(), cache.entries, it);
				return TRUE;
			}
			cache.entries.erase(it);
			break;
		}
		lookupTiming.finish();
		// Counts lookup misses, not successful opens or admitted cache entries.
		{
			rts::frame_timing::Scope missTiming(rts::frame_timing::AudioSampleMiss);
		}
		SamplePcmCache::Entry entry;
		entry.fileName = key;
#if defined(_WIN64)
		entry.path = resolvePath(fileName, (cache.fast || cache.guarded) ? &entry.probe : nullptr);
#else
		entry.path = resolvePath(fileName);
#endif
		std::error_code error;
		entry.loose = std::filesystem::exists(entry.path, error) && !error;
		if (error) return openUncached();
#if defined(_WIN64)
		if (entry.loose && entry.probe.reusedPrefix) return openUncached();
#endif
		if (entry.loose) {
			entry.fileSize = std::filesystem::file_size(entry.path, error);
			if (error) return openUncached();
			entry.writeTime = std::filesystem::last_write_time(entry.path, error);
			if (error) return openUncached();
		}
#if defined(_WIN64)
		// resolvePath already admitted this exact name above. Only the live
		// absence proof permits a direct virtual read. Never open a loose
		// file using a previously resolved path.
		if ((cache.recycle || cache.submit) && cache.guarded && !entry.loose && !entry.path.empty()
			&& entry.probe.ordinaryRoot && cache.rootGuard.confirms(entry.probe.name, entry.probe.reusedPrefix)) {
			if (cache.submit && !entry.probe.reusedPrefix)
				cache.rootGuard.rememberPrefix(entry.probe.name, entry.path);
			rts::frame_timing::Scope timing(rts::frame_timing::AudioStreamOpen);
			if (!openVirtualStream(fileName, stream, true) || !stream) return FALSE;
		} else if (entry.probe.reusedPrefix) {
			return openUncached();
		} else
#endif
		if (!openStream(fileName, stream, true) || stream == nullptr) return FALSE;
		const Real duration = stream->durationMS();
		if (!std::isfinite(duration) || duration <= 0.0f || duration > 8000.0f) return TRUE;
		const UnsignedInt frameLimit = static_cast<UnsignedInt>(std::min<std::size_t>(
			MAX_CACHED_SAMPLE_FRAMES, cache.budget->limit / OUTPUT_BYTES_PER_FRAME));
		const double expectedFrames = std::ceil(static_cast<double>(duration)
			* OUTPUT_SAMPLE_RATE / 1000.0);
		if (frameLimit == 0 || static_cast<double>(duration) * OUTPUT_SAMPLE_RATE / 1000.0
			> frameLimit || !cache.makeRoom(static_cast<std::size_t>(expectedFrames)
				* OUTPUT_BYTES_PER_FRAME)) return TRUE;

		rts::frame_timing::Scope fillTiming(rts::frame_timing::AudioSampleFill);
		rts::producer_cpu::Scope fill(rts::producer_cpu::AudioSampleFill);
		// End the fill attempt before every explicit fallback, just as exception
		// unwinding ends it before the outer catch. Neither metric is a success count.
		auto openAfterFill = [&]() -> Bool {
			fillTiming.finish();
			fill.finish();
			return openUncached();
		};
		AudioPcmChunk pcm;
		std::size_t blockBytes = 0;
#if defined(_WIN64)
		std::unique_ptr<SamplePcmCache::Pcm::Blocks> blocks;
		if (cache.recycle) blocks = std::make_unique<SamplePcmCache::Pcm::Blocks>();
#endif
		while (pcm.frameCount < frameLimit) {
			AudioPcmChunk part;
			const UnsignedInt request = (std::min)(MAX_OUTPUT_FRAMES,
				frameLimit - pcm.frameCount);
			if (!stream->readPcm(part, request)) {
				if (pcm.frameCount == 0 || !stream->isEnded()) return openAfterFill();
				break;
			}
			if (part.frameCount == 0 || part.frameCount > request
				|| part.sampleRate != OUTPUT_SAMPLE_RATE || part.channels != OUTPUT_CHANNELS
				|| part.format != AudioPcmFormat::SIGNED_16_INTERLEAVED_LITTLE_ENDIAN
				|| part.data.size() != static_cast<std::size_t>(part.frameCount)
					* OUTPUT_BYTES_PER_FRAME) return openAfterFill();
#if defined(_WIN64)
			if (blocks) {
				part.data.shrink_to_fit();
				blockBytes += part.data.capacity();
				blocks->emplace_back(std::move(part.data));
			}
#endif
			if (pcm.frameCount == 0) {
				pcm = std::move(part);
			} else {
				if (pcm.sourceChannels != part.sourceChannels) pcm.sourceChannels = 0;
				if (!blockBytes) pcm.data.insert(pcm.data.end(), part.data.begin(), part.data.end());
				pcm.frameCount += part.frameCount;
			}
			if (stream->isEnded()) break;
		}
		if (!stream->isEnded()) {
			AudioPcmChunk extra;
			if (stream->readPcm(extra, 1U) || !stream->isEnded()) return openAfterFill();
		}
		const bool looseExists = std::filesystem::exists(entry.path, error);
		if (error || looseExists != entry.loose) return openAfterFill();
		if (entry.loose) {
			const auto size = std::filesystem::file_size(entry.path, error);
			if (error || size != entry.fileSize) return openAfterFill();
			const auto time = std::filesystem::last_write_time(entry.path, error);
			if (error || time != entry.writeTime) return openAfterFill();
#if defined(_WIN64)
			// If the original lookup went through a link, always verify the
			// canonical name even after the link becomes an ordinary file.
			if (cache.fast && !entry.probe.confirms(true, size, time)) entry.probe.name.clear();
#endif
		}
		pcm.data.shrink_to_fit();
		const std::size_t charge = pcm.data.capacity() + blockBytes;
		if (!cache.makeRoom(charge)) return openAfterFill();
		auto cached = std::make_shared<SamplePcmCache::Pcm>(std::move(pcm), cache.budget, charge);
#if defined(_WIN64)
		cached->blocks = std::move(blocks);
#endif
		entry.pcm = std::move(cached);
		stream = std::make_unique<SamplePcmCache::Stream>(entry.pcm);
		cache.entries.push_front(std::move(entry));
		return TRUE;
	// Cache population is optional; contain either allocator's OOM at the
	// existing fallback boundary and retry without publishing partial cache.
	} catch (...) {
		return openUncached();
	}
}

Bool FileAudioAssetSource::decodePcmAt(const AsciiString &fileName, AudioPcmChunk &chunk,
	UnsignedInt maxFrames, UnsignedInt startFrame) const
{
	const std::string path = resolvePath(fileName);
	if (path.empty()) {
		chunk = {};
		return FALSE;
	}
	std::error_code error;
	const bool looseExists = std::filesystem::exists(path, error) && !error;
	WaveInfo info;
	if (readWaveInfo(path, info)) {
		return decodeWave(path, chunk, maxFrames, startFrame) ? TRUE : FALSE;
	}
	if (!looseExists) {
		std::vector<std::uint8_t> bytes;
		std::string identity;
		if (readVirtualFile(fileName, bytes, identity)) {
			if (decodeWaveBuffer(bytes, chunk, maxFrames, startFrame)) {
				return TRUE;
			}
#if defined(RTS_HAS_FFMPEG)
			if (decodeWithFFmpeg(bytes, chunk, maxFrames, startFrame)) {
				return TRUE;
			}
#endif
		}
	}
#if defined(RTS_HAS_FFMPEG)
	if (decodeWithFFmpeg(path, chunk, maxFrames, startFrame)) {
		return TRUE;
	}
#endif
	return FALSE;
}

const void *FileAudioAssetSource::getFileIdentity(const AsciiString &fileName) const
{
	const std::string path = resolvePath(fileName);
	std::error_code error;
	if (!path.empty() && std::filesystem::exists(path, error) && !error) {
		for (std::string &identity : m_identityPaths) {
			if (identity == path) {
				return &identity;
			}
		}
		m_identityPaths.push_back(path);
		return &m_identityPaths.back();
	}
	if (const void *cachedIdentity = findVirtualIdentity(fileName)) {
		return cachedIdentity;
	}
	std::vector<std::uint8_t> bytes;
	std::string identity;
	if (!readVirtualFile(fileName, bytes, identity)) {
		return nullptr;
	}
	return findVirtualIdentity(fileName);
}

Bool FileAudioAssetSource::matchesFileIdentity(const AsciiString &fileName,
	const void *callerIdentity) const
{
	if (callerIdentity == nullptr) {
		return FALSE;
	}
	const std::string path = resolvePath(fileName);
	std::error_code error;
	if (!path.empty() && std::filesystem::exists(path, error) && !error
		&& callerIdentity == getFileIdentity(fileName)) {
		return TRUE;
	}
	if (m_virtualSource != nullptr
		&& m_virtualSource->matchesIdentity(fileName, callerIdentity)) {
		return TRUE;
	}
	return callerIdentity == findVirtualIdentity(fileName);
}

Bool FileAudioAssetSource::getEventDurationMS(const AsciiString &attackFile,
	const AsciiString &mainFile, const AsciiString &decayFile, Real &durationMS) const
{
	durationMS = 0.0f;
	const AsciiString files[] = { attackFile, mainFile, decayFile };
	for (const AsciiString &fileName : files) {
		if (fileName.isEmpty()) {
			continue;
		}
		Real part = 0.0f;
		if (!getDurationMS(fileName, part)) {
			durationMS = 0.0f;
			return FALSE;
		}
		durationMS += part;
	}
	return TRUE;
}
