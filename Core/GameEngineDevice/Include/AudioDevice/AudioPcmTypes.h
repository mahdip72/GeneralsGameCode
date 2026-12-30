#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

enum class AudioPcmFormat : std::uint8_t
{
	SIGNED_16_INTERLEAVED_LITTLE_ENDIAN
};

enum class AudioPcmSubmitResult : std::uint8_t
{
	ACCEPTED,
	DROPPED,
	FAILED
};

struct AudioPcmChunk
{
	std::uint32_t sampleRate = 0;
	std::uint16_t channels = 0;
	// Original decoded channel count before normalization to the native PCM
	// format. Zero means that the producer has no provenance information.
	std::uint16_t sourceChannels = 0;
	AudioPcmFormat format = AudioPcmFormat::SIGNED_16_INTERLEAVED_LITTLE_ENDIAN;
	std::uint32_t frameCount = 0;
	std::int64_t startSample = 0;
	std::uint64_t generation = 0;
	std::uint64_t sequence = 0;
	bool discontinuity = false;
	std::vector<std::uint8_t> data;
#if defined(_WIN64)
	// Immutable, separately owned storage for one complete cached sample
	// block. No reference to the producer's stream, cache or budget crosses
	// to the playback owner.
	class Block
	{
	public:
		Block() = default;
		explicit Block(std::vector<std::uint8_t> &&bytes) :
			m_bytes(std::make_shared<const std::vector<std::uint8_t>>(std::move(bytes))) {}
		explicit operator bool() const noexcept { return m_bytes != nullptr; }
		const std::uint8_t *bytes() const noexcept { return m_bytes ? m_bytes->data() : nullptr; }
		std::size_t size() const noexcept { return m_bytes ? m_bytes->size() : 0; }
		std::size_t capacity() const noexcept { return m_bytes ? m_bytes->capacity() : 0; }
	private:
		std::shared_ptr<const std::vector<std::uint8_t>> m_bytes;
	};
	Block cached;
#endif

	std::size_t byteSize() const noexcept
	{
#if defined(_WIN64)
		// Reject ambiguous payloads and storage exceeding its queue charge.
		if (cached) return !data.capacity() && cached.capacity() == cached.size() ? cached.size() : 0;
#endif
		return data.size();
	}
	const std::uint8_t *bytes() const noexcept
	{
#if defined(_WIN64)
		if (cached) return cached.bytes();
#endif
		return data.data();
	}
};

class AudioPcmSink
{
public:
	virtual ~AudioPcmSink() = default;
	// A producer may reserve capacity before decoding input that cannot be
	// replayed.  The default keeps unbounded/device-free sinks compatible.
	virtual bool canAccept(std::size_t submissions) const noexcept
	{
		(void)submissions;
		return true;
	}
	// Submission always consumes the chunk. A bounded sink reports DROPPED
	// instead of asking the decoder to retry consumed input; FAILED is terminal.
	virtual AudioPcmSubmitResult submit(AudioPcmChunk &&chunk) = 0;
	virtual void reset(std::uint64_t generation) = 0;
	// Owner-side teardown hook.  The default keeps device-free sinks source
	// compatible; native sinks use it to quiesce producer/voice state.
	virtual void close() noexcept {}
	// End-of-stream is separate from reset/close: accepted PCM may still be
	// queued in a hardware sink after the decoder reaches EOF.
	virtual void endOfStream() noexcept {}
	virtual bool isDrained() const noexcept { return true; }
	// Owner-side service point for sinks whose completion state is callback
	// driven. Device-free sinks have nothing to service.
	virtual bool serviceSink() noexcept { return true; }
	// Native sinks can apply gain to PCM that is already queued. Returning false
	// asks wrappers to retain their software-scaling fallback.
	virtual bool setOutputGain(double gain) noexcept
	{
		(void)gain;
		return false;
	}
	// Optional owner-provided playback position for audio-master video timing.
	// Sinks without a hardware/playback clock use the injected monotonic fallback.
	virtual bool getPlayedSample(std::int64_t &sample) const noexcept
	{
		(void)sample;
		return false;
	}
};
