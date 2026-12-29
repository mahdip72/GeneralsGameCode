#include <Utility/CppMacros.h>
#include "Lib/BaseType.h"
#include "Lib/SkirmishCadence.h"

#include "AudioDevice/AudioManagerFactory.h"
#include "AudioDevice/NullAudioManager.h"

#include "Common/AudioAffect.h"
#include "Common/AudioEventInfo.h"
#include "Common/AudioHandleSpecialValues.h"
#include "Common/AudioSettings.h"
#include "Common/GameAudio.h"
#include "XAudio2AudioDevice/IXAudio2AudioEngineBackend.h"
#include "XAudio2AudioDevice/NativeAudioCompatibility.h"
#include "XAudio2AudioDevice/XAudio2AudioManager.h"
#include "XAudio2AudioDevice/XAudio2AudioService.h"
#include "XAudio2AudioDevice/XAudio2PcmVoice.h"

#include <cstdio>
#include <cstdint>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <type_traits>
#include <vector>

class View;
extern View *TheTacticalView;
extern int g_nativeAudioBaseUpdateCalls;
extern Bool g_nativeAudioShroudedForTest;
extern Bool g_nativeAudioDeadObjectForTest;
extern Bool g_nativeAudioNullPositionForTest;
extern Real g_nativeAudioGeneratedDelayForTest;
extern Coord3D g_nativeAudioObjectPositionForTest;

static_assert(std::is_base_of<AudioManager, NullAudioManager>::value,
	"NullAudioManager must implement the common AudioManager contract");
static_assert(!std::is_base_of<LegacyVideoAudioInterface, NullAudioManager>::value,
	"NullAudioManager must not inherit the legacy video audio contract");

namespace
{
	int failures = 0;

	void check(bool condition, const char *message)
	{
		if (!condition) {
			std::fprintf(stderr, "FAIL: %s\n", message);
			++failures;
		}
	}

	std::uint32_t readEncodedFrame(const std::vector<std::uint8_t> &bytes)
	{
		if (bytes.size() < 4U) {
			return (std::numeric_limits<std::uint32_t>::max)();
		}
		return static_cast<std::uint32_t>(bytes[0])
			| (static_cast<std::uint32_t>(bytes[1]) << 8U)
			| (static_cast<std::uint32_t>(bytes[2]) << 16U)
			| (static_cast<std::uint32_t>(bytes[3]) << 24U);
	}

	void writeWaveFile(const std::filesystem::path &path, UnsignedInt durationMS)
	{
		const UnsignedInt sampleRate = 48000U;
		const UnsignedShort channels = 2U;
		const UnsignedInt bytesPerFrame = channels * sizeof(Short);
		const UnsignedInt frames = durationMS * sampleRate / 1000U;
		std::ofstream output(path, std::ios::binary | std::ios::trunc);
		check(output.good(), "manager real fixture opens for writing");
		auto writeU16 = [&output](UnsignedShort value) {
			output.put(static_cast<char>(value & 0xffU));
			output.put(static_cast<char>((value >> 8U) & 0xffU));
		};
		auto writeU32 = [&output](UnsignedInt value) {
			for (UnsignedInt shift = 0; shift < 32U; shift += 8U) {
				output.put(static_cast<char>((value >> shift) & 0xffU));
			}
		};
		output.write("RIFF", 4);
		writeU32(36U + frames * bytesPerFrame);
		output.write("WAVEfmt ", 8);
		writeU32(16U);
		writeU16(1U);
		writeU16(channels);
		writeU32(sampleRate);
		writeU32(sampleRate * bytesPerFrame);
		writeU16(static_cast<UnsignedShort>(bytesPerFrame));
		writeU16(16U);
		output.write("data", 4);
		writeU32(frames * bytesPerFrame);
		for (UnsignedInt frame = 0; frame < frames; ++frame) {
			writeU16(static_cast<UnsignedShort>(frame & 0x7fffU));
			writeU16(static_cast<UnsignedShort>((frame + 1U) & 0x7fffU));
		}
		check(output.good(), "manager real fixture is fully written");
	}

	class FakeVoice final : public IXAudio2PcmVoiceBackend
	{
	public:
		FakeVoice(Bool failCreate, Bool failSubmit, Bool failStop, Bool failFlush,
			int *totalSubmitCalls, int *activeVoiceCount, int *peakVoiceCount) :
			m_failCreate(failCreate),
			m_failSubmit(failSubmit),
			m_failStop(failStop),
			m_failFlush(failFlush),
			m_totalSubmitCalls(totalSubmitCalls),
			m_activeVoiceCount(activeVoiceCount),
			m_peakVoiceCount(peakVoiceCount)
		{
		}
		HRESULT create(const WAVEFORMATEX &, IXAudio2VoiceCallback *callback) noexcept override
		{
			if (m_failCreate) {
				return E_FAIL;
			}
			m_callback = callback;
			++(*m_activeVoiceCount);
			*m_peakVoiceCount = std::max(*m_peakVoiceCount, *m_activeVoiceCount);
			m_created = TRUE;
			return S_OK;
		}
		HRESULT create(const WAVEFORMATEX &format, IXAudio2VoiceCallback *callback,
			float maxRatio) noexcept override
		{
			maxFrequencyRatio = maxRatio;
			return create(format, callback);
		}
		HRESULT submit(const XAUDIO2_BUFFER &buffer) noexcept override
		{
			if (m_failSubmit) {
				return E_FAIL;
			}
			if (submitCalls == 0) {
				firstSubmitVolumeCalls = volumeCalls;
				firstSubmitMatrixCalls = matrixCalls;
				firstSubmitFrequencyRatioCalls = frequencyRatioCalls;
			}
			m_lastContext = buffer.pContext;
			m_pendingContexts.push_back(buffer.pContext);
			if (buffer.pAudioData != nullptr && buffer.AudioBytes != 0) {
				submittedAudio.emplace_back(buffer.pAudioData,
					buffer.pAudioData + buffer.AudioBytes);
			} else {
				submittedAudio.emplace_back();
			}
			++submitCalls;
			if (m_totalSubmitCalls != nullptr) {
				++(*m_totalSubmitCalls);
			}
			return S_OK;
		}
		HRESULT start() noexcept override
		{
			++startCalls;
			playbackStarted = TRUE;
			return S_OK;
		}
		HRESULT stop() noexcept override { return m_failStop ? E_FAIL : S_OK; }
		HRESULT flush() noexcept override { return m_failFlush ? E_FAIL : S_OK; }
		HRESULT setVolume(float volume) noexcept override
		{
			lastVolume = volume;
			++volumeCalls;
			return S_OK;
		}
		HRESULT setFrequencyRatio(float ratio) noexcept override
		{
			++frequencyRatioCalls;
			lastFrequencyRatio = ratio;
			return frequencyRatioResult;
		}
		HRESULT setOutputMatrix(UINT32 sourceChannels, UINT32 destinationChannels,
			const float *matrix) noexcept override
		{
			matrixSourceChannels = sourceChannels;
			matrixDestinationChannels = destinationChannels;
			lastMatrix.assign(matrix, matrix + sourceChannels * destinationChannels);
			++matrixCalls;
			return S_OK;
		}
		HRESULT pause() noexcept override { playbackStarted = FALSE; return S_OK; }
		HRESULT resume() noexcept override
		{
			++resumeCalls;
			playbackStarted = TRUE;
			return S_OK;
		}
		HRESULT getCriticalError() const noexcept override { return S_OK; }
		void destroy() noexcept override
		{
			if (m_created) {
				--(*m_activeVoiceCount);
				m_created = FALSE;
			}
			m_callback = nullptr;
		}
		Bool completeLastBuffer() noexcept
		{
			if (m_callback == nullptr || m_pendingContexts.empty()) {
				return FALSE;
			}
			void *context = m_pendingContexts.back();
			m_pendingContexts.pop_back();
			if (context == m_lastContext) {
				m_lastContext = m_pendingContexts.empty() ? nullptr : m_pendingContexts.back();
			}
			m_callback->OnBufferEnd(context);
			return TRUE;
		}
		Bool completeOldestBuffer() noexcept
		{
			if (m_callback == nullptr || m_pendingContexts.empty()) {
				return FALSE;
			}
			void *context = m_pendingContexts.front();
			m_pendingContexts.erase(m_pendingContexts.begin());
			if (context == m_lastContext) {
				m_lastContext = m_pendingContexts.empty() ? nullptr : m_pendingContexts.back();
			}
			m_callback->OnBufferEnd(context);
			return TRUE;
		}
		int submitCalls = 0;
		int startCalls = 0;
		int resumeCalls = 0;
		Bool playbackStarted = FALSE;
		int firstSubmitVolumeCalls = 0;
		int firstSubmitMatrixCalls = 0;
		int firstSubmitFrequencyRatioCalls = 0;
		int frequencyRatioCalls = 0;
		float lastFrequencyRatio = 1.0f;
		float maxFrequencyRatio = 0.0f;
		HRESULT frequencyRatioResult = S_OK;
		float lastVolume = 0.0f;
		int volumeCalls = 0;
		UINT32 matrixSourceChannels = 0;
		UINT32 matrixDestinationChannels = 0;
		int matrixCalls = 0;
		std::vector<float> lastMatrix;
		std::vector<std::vector<std::uint8_t>> submittedAudio;

	private:
		Bool m_failCreate;
		Bool m_failSubmit;
		Bool m_failStop;
		Bool m_failFlush;
		int *m_totalSubmitCalls;
		int *m_activeVoiceCount;
		int *m_peakVoiceCount;
		Bool m_created = FALSE;
		IXAudio2VoiceCallback *m_callback = nullptr;
		void *m_lastContext = nullptr;
		std::vector<void *> m_pendingContexts;
	};

	class FakeEngine final : public IXAudio2AudioEngineBackend
	{
	public:
		HRESULT open(CriticalErrorCallback callback, void *context) noexcept override
		{
			++openCalls;
			m_callback = callback;
			m_context = context;
			return S_OK;
		}
		HRESULT start() noexcept override { ++startCalls; return S_OK; }
		HRESULT getOutputDetails(XAudio2OutputDetails &details) const noexcept override
		{
			details.channelMask = SPEAKER_STEREO;
			details.channelCount = 2;
			return S_OK;
		}
		HRESULT createPcmVoice(std::unique_ptr<IXAudio2PcmVoiceBackend> &voice) noexcept override
		{
			if (failCreateVoice) {
				return E_FAIL;
			}
			std::unique_ptr<FakeVoice> created = std::make_unique<FakeVoice>(
				failVoiceCreate, failSubmit, failStop, failFlush, &totalSubmitCalls,
				&activeVoiceCount, &peakVoiceCount);
			lastVoice = created.get();
			created->frequencyRatioResult = failFrequencyRatio ? E_FAIL : S_OK;
			voices.push_back(lastVoice);
			voice = std::move(created);
			return S_OK;
		}
		HRESULT stop() noexcept override { ++stopCalls; return S_OK; }
		HRESULT close() noexcept override { ++closeCalls; return S_OK; }
		void emitCritical(HRESULT error) noexcept
		{
			if (m_callback != nullptr) {
				m_callback(m_context, error);
			}
		}
		FakeVoice *lastVoice = nullptr;
		std::vector<FakeVoice *> voices;
		Bool failCreateVoice = FALSE;
		Bool failVoiceCreate = FALSE;
		Bool failSubmit = FALSE;
		Bool failStop = FALSE;
		Bool failFlush = FALSE;
		Bool failFrequencyRatio = FALSE;
		int totalSubmitCalls = 0;
		int activeVoiceCount = 0;
		int peakVoiceCount = 0;
		int openCalls = 0;
		int startCalls = 0;
		int stopCalls = 0;
		int closeCalls = 0;

	private:
		CriticalErrorCallback m_callback = nullptr;
		void *m_context = nullptr;
	};

	class FixtureEvent final : public AudioEventRTS
	{
	public:
		explicit FixtureEvent(const AsciiString &name) : AudioEventRTS(name) {}
		void setDelayForTest(Real delay) { m_delay = delay; }
		void setPitchShiftForTest(Real pitchShift) { m_pitchShift = pitchShift; }
	};

	class CountingPcmStream final : public AudioPcmStream
	{
	public:
		CountingPcmStream(UnsignedInt totalFrames, std::vector<UnsignedInt> &readStarts,
			std::vector<UnsignedInt> &readBounds, Real durationMS, int &destroyedCount) :
			m_totalFrames(totalFrames),
			m_readStarts(readStarts),
			m_readBounds(readBounds),
			m_durationMS(durationMS),
			m_destroyedCount(destroyedCount)
		{
		}
		~CountingPcmStream() override { ++m_destroyedCount; }

		UnsignedInt sampleRate() const override { return 48000U; }
		Real durationMS() const override
		{
			return m_durationMS;
		}
		Bool readPcm(AudioPcmChunk &chunk, UnsignedInt maxFrames) override
		{
			m_readStarts.push_back(m_nextFrame);
			m_readBounds.push_back(maxFrames);
			if (maxFrames == 0 || m_nextFrame >= m_totalFrames) {
				chunk = {};
				return FALSE;
			}
			const UnsignedInt frameCount = std::min(maxFrames, m_totalFrames - m_nextFrame);
			chunk.sampleRate = 48000U;
			chunk.channels = 2U;
			chunk.format = AudioPcmFormat::SIGNED_16_INTERLEAVED_LITTLE_ENDIAN;
			chunk.frameCount = frameCount;
			chunk.startSample = static_cast<std::int64_t>(m_nextFrame);
			chunk.data.assign(static_cast<std::size_t>(frameCount) * 4U, 0x5aU);
			m_nextFrame += frameCount;
			return TRUE;
		}
		Bool isEnded() const override { return m_nextFrame >= m_totalFrames ? TRUE : FALSE; }

	private:
		UnsignedInt m_totalFrames;
		UnsignedInt m_nextFrame = 0;
		std::vector<UnsignedInt> &m_readStarts;
		std::vector<UnsignedInt> &m_readBounds;
		Real m_durationMS;
		int &m_destroyedCount;
	};

	class StreamingAudioAssetSource final : public AudioAssetSource
	{
	public:
		explicit StreamingAudioAssetSource(UnsignedInt totalFrames, Real durationMS = 0.0f,
			Bool unknownDuration = FALSE) :
			m_totalFrames(totalFrames),
			m_durationMS(unknownDuration ? 0.0f : durationMS > 0.0f ? durationMS : static_cast<Real>(
				(static_cast<std::uint64_t>(totalFrames) * 1000U + 24000U) / 48000U))
		{
		}

		Bool getDurationMS(const AsciiString &, Real &durationMS) const override
		{
			++getDurationCalls;
			durationMS = m_durationMS;
			return TRUE;
		}
		Bool decodePcm(const AsciiString &, AudioPcmChunk &chunk, UnsignedInt) const override
		{
			++decodePcmCalls;
			chunk = {};
			return FALSE;
		}
		Bool decodePcmAt(const AsciiString &, AudioPcmChunk &chunk,
			UnsignedInt, UnsignedInt) const override
		{
			++decodePcmAtCalls;
			chunk = {};
			return FALSE;
		}
		Bool openPcmStream(const AsciiString &, std::unique_ptr<AudioPcmStream> &stream) const override
		{
			++openStreamCalls;
			stream = std::make_unique<CountingPcmStream>(
				m_totalFrames, readStarts, readBounds, m_durationMS, destroyedStreamCount);
			return TRUE;
		}
		const void *getFileIdentity(const AsciiString &) const override
		{
			return this;
		}

		mutable int openStreamCalls = 0;
		mutable int destroyedStreamCount = 0;
		mutable int getDurationCalls = 0;
		mutable int decodePcmCalls = 0;
		mutable int decodePcmAtCalls = 0;
		mutable std::vector<UnsignedInt> readStarts;
		mutable std::vector<UnsignedInt> readBounds;

	private:
		UnsignedInt m_totalFrames;
		Real m_durationMS;
	};

	class LegacyAudioAssetSource final : public AudioAssetSource
	{
	public:
		explicit LegacyAudioAssetSource(UnsignedInt totalFrames, Bool materialize = TRUE,
			UnsignedInt sampleRate = 48000U, UnsignedShort channels = 2U) :
			m_totalFrames(totalFrames), m_materialize(materialize), m_sampleRate(sampleRate),
			m_channels(channels)
		{
		}

		Bool getDurationMS(const AsciiString &, Real &durationMS) const override
		{
			durationMS = static_cast<Real>(m_totalFrames) * 1000.0f
				/ static_cast<Real>(m_sampleRate);
			return TRUE;
		}
		Bool decodePcm(const AsciiString &, AudioPcmChunk &chunk,
			UnsignedInt maxFrames) const override
		{
			decodeBounds.push_back(maxFrames);
			if (maxFrames == 0) {
				chunk = {};
				return FALSE;
			}
			if (!m_materialize && maxFrames > 1U) {
				chunk = {};
				return FALSE;
			}
			const UnsignedInt frameCount = std::min(maxFrames, m_totalFrames);
			chunk.sampleRate = m_sampleRate;
			chunk.channels = m_channels;
			chunk.format = AudioPcmFormat::SIGNED_16_INTERLEAVED_LITTLE_ENDIAN;
			chunk.frameCount = frameCount;
			chunk.startSample = 0;
			const std::size_t bytesPerFrame = static_cast<std::size_t>(m_channels) * sizeof(Short);
			chunk.data.assign(static_cast<std::size_t>(frameCount) * bytesPerFrame, 0U);
			for (UnsignedInt frame = 0; frame < frameCount; ++frame) {
				for (std::size_t byte = 0; byte < std::min<std::size_t>(4U, bytesPerFrame); ++byte) {
					chunk.data[static_cast<std::size_t>(frame) * bytesPerFrame + byte]
						= static_cast<std::uint8_t>((frame >> (byte * 8U)) & 0xffU);
				}
			}
			return TRUE;
		}
		const void *getFileIdentity(const AsciiString &) const override
		{
			return this;
		}

		mutable std::vector<UnsignedInt> decodeBounds;

	private:
		UnsignedInt m_totalFrames;
		Bool m_materialize;
		UnsignedInt m_sampleRate;
		UnsignedShort m_channels;
	};

	class BoundedRangeAudioAssetSource final : public AudioAssetSource
	{
	public:
		explicit BoundedRangeAudioAssetSource(UnsignedInt totalFrames) :
			m_totalFrames(totalFrames)
		{
		}

		Bool getDurationMS(const AsciiString &, Real &durationMS) const override
		{
			durationMS = static_cast<Real>(m_totalFrames) * 1000.0f / 48000.0f;
			return TRUE;
		}
		Bool decodePcm(const AsciiString &, AudioPcmChunk &chunk,
			UnsignedInt maxFrames) const override
		{
			decodePcmBounds.push_back(maxFrames);
			if (maxFrames > 48000U) {
				chunk = {};
				return FALSE;
			}
			return decodeRange(chunk, maxFrames, 0);
		}
		Bool decodePcmAt(const AsciiString &, AudioPcmChunk &chunk,
			UnsignedInt maxFrames, UnsignedInt startFrame) const override
		{
			decodeStarts.push_back(startFrame);
			decodeRangeBounds.push_back(maxFrames);
			return decodeRange(chunk, maxFrames, startFrame);
		}
		Bool supportsPcmRangeDecode() const override { return TRUE; }

		mutable std::vector<UnsignedInt> decodePcmBounds;
		mutable std::vector<UnsignedInt> decodeStarts;
		mutable std::vector<UnsignedInt> decodeRangeBounds;

	private:
		Bool decodeRange(AudioPcmChunk &chunk, UnsignedInt maxFrames,
			UnsignedInt startFrame) const
		{
			if (maxFrames == 0 || startFrame >= m_totalFrames) {
				chunk = {};
				return FALSE;
			}
			const UnsignedInt frameCount = std::min(maxFrames, m_totalFrames - startFrame);
			chunk.sampleRate = 48000U;
			chunk.channels = 2U;
			chunk.format = AudioPcmFormat::SIGNED_16_INTERLEAVED_LITTLE_ENDIAN;
			chunk.frameCount = frameCount;
			chunk.startSample = static_cast<std::int64_t>(startFrame);
			chunk.data.resize(static_cast<std::size_t>(frameCount) * 4U);
			for (UnsignedInt frame = 0; frame < frameCount; ++frame) {
				const UnsignedInt absoluteFrame = startFrame + frame;
				for (UnsignedInt byte = 0; byte < 4U; ++byte) {
					chunk.data[static_cast<std::size_t>(frame) * 4U + byte]
						= static_cast<std::uint8_t>((absoluteFrame >> (byte * 8U)) & 0xffU);
				}
			}
			return TRUE;
		}

		UnsignedInt m_totalFrames;
	};
}

int main()
{
#if defined(_MSC_VER)
	_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
	AudioSettings cacheBudgetSettings;
	cacheBudgetSettings.m_maxCacheSize = 4194304U;
#if defined(_WIN64)
	check(cacheBudgetSettings.nativeSamplePcmCacheBudgetInBytes() == 67108864U,
		"shipped legacy 4 MiB value defaults to a 64 MiB x64 native SFX cache");
#else
	check(cacheBudgetSettings.nativeSamplePcmCacheBudgetInBytes() == 4194304U,
		"shipped legacy 4 MiB value remains exact on non-x64 builds");
#endif
	cacheBudgetSettings.m_hasNativeSamplePcmCacheBudget = TRUE;
	cacheBudgetSettings.m_nativeSamplePcmCacheBudgetInBytes = 4194304U;
	check(cacheBudgetSettings.nativeSamplePcmCacheBudgetInBytes() == 4194304U,
		"explicit native 4 MiB override remains exact");
	cacheBudgetSettings.m_nativeSamplePcmCacheBudgetInBytes = 0;
	check(cacheBudgetSettings.nativeSamplePcmCacheBudgetInBytes() == 0,
		"explicit native zero disables cache despite the legacy default");
	cacheBudgetSettings.m_hasNativeSamplePcmCacheBudget = FALSE;
	cacheBudgetSettings.m_maxCacheSize = 123456U;
	check(cacheBudgetSettings.nativeSamplePcmCacheBudgetInBytes() == 123456U,
		"non-default legacy cache budget remains exact");
	cacheBudgetSettings.m_maxCacheSize = 0;
	check(cacheBudgetSettings.nativeSamplePcmCacheBudgetInBytes() == 0,
		"legacy zero cache budget remains disabled");
	const std::filesystem::path realRoot = std::filesystem::temp_directory_path()
		/ ("rts-native-audio-manager-real-source-" + std::to_string(GetCurrentProcessId()));
	std::filesystem::create_directories(realRoot);
	const std::filesystem::path realAttack = realRoot / "attack.wav";
	const std::filesystem::path realMain = realRoot / "main.wav";
	const std::filesystem::path realDecay = realRoot / "decay.wav";
	const std::filesystem::path realReplacement = realRoot / "replacement.wav";
	writeWaveFile(realAttack, 100U);
	writeWaveFile(realMain, 400U);
	writeWaveFile(realDecay, 50U);
	writeWaveFile(realReplacement, 100U);

	AudioManager *dummy = AudioManagerFactory::create(true);
	check(dummy != nullptr && dummy->getDevice() == nullptr,
		"factory dummy remains device-free");
	check(dummy != nullptr && dummy->getLegacyVideoAudioInterface() == nullptr,
		"x64 factory dummy exposes no legacy video-audio capability");
	delete dummy;
	AudioManager *native = AudioManagerFactory::create(false);
	XAudio2AudioManager *nativeManager = dynamic_cast<XAudio2AudioManager *>(native);
	check(native != nullptr && native->getLegacyVideoAudioInterface() == nullptr,
		"x64 factory native manager exposes no legacy video-audio capability");
	check(nativeManager != nullptr && nativeManager->getAssetSource() != nullptr,
		"x64 factory wires a neutral production asset source into the native manager");
	check(nativeManager != nullptr
		&& dynamic_cast<FileAudioAssetSource *>(nativeManager->getAssetSource()) != nullptr,
		"x64 factory selects the filesystem/container decoder rather than a synthetic catalog");
	check(nativeManager != nullptr
		&& nativeManager->getFileLengthMS(AsciiString(realAttack.string().c_str())) == 100.0f,
		"factory-created native manager exposes exact real-file script duration");
	delete native;

	NullAudioManager nullManager;
	check(nullManager.getDevice() == nullptr, "NullAudioManager has no device");
	check(nullManager.getLegacyVideoAudioInterface() == nullptr,
		"NullAudioManager exposes no legacy video-audio capability");
	check(dynamic_cast<FileAudioAssetSource *>(nullManager.getAssetSource()) != nullptr,
		"NullAudioManager uses the same production-neutral asset source");
	check(nullManager.getFileLengthMS(AsciiString(realAttack.string().c_str())) == 100.0f,
		"NullAudioManager exposes exact real-file script duration");
	nullManager.update();
	nullManager.reset();

	std::unique_ptr<FakeEngine> ownedEngine = std::make_unique<FakeEngine>();
	FakeEngine *engine = ownedEngine.get();
	XAudio2AudioService service(std::move(ownedEngine));
	AudioAssetCatalog catalog;
	catalog.setDurationMS(AsciiString("attack.wav"), 100.0f);
	catalog.setDurationMS(AsciiString("main.wav"), 400.0f);
	catalog.setDurationMS(AsciiString("decay.wav"), 50.0f);
	catalog.setDurationMS(AsciiString("long.wav"), 2500.0f);
	{
		XAudio2AudioService capacityService(std::make_unique<FakeEngine>());
		XAudio2AudioManager capacityManager(&capacityService, &catalog);
		AudioSettings capacitySettings;
		capacitySettings.m_sampleCount2D = 4;
		capacitySettings.m_sampleCount3D = 25;
		capacitySettings.m_streamCount = 3;
		capacitySettings.m_defaultSpeakerType3D = 0;
		capacityManager.setAudioSettingsForTest(&capacitySettings);
		capacityManager.init();
		check(capacityManager.getNum3DSamples() == 57U
			&& capacityManager.getNum2DSamples() == 4U && capacityManager.getNumStreams() == 3U,
			"native 3D capacity expands to the adaptive ceiling after 2D and stream reservations");
		capacitySettings.m_sampleCount2D = 40;
		capacitySettings.m_streamCount = 30;
		capacityManager.init();
		check(capacityManager.getNum3DSamples() == 25U,
			"reservations above the adaptive target do not underflow or shrink configured 3D capacity");
		capacitySettings.m_sampleCount2D = 4;
		capacitySettings.m_sampleCount3D = 80;
		capacitySettings.m_streamCount = 3;
		capacityManager.init();
		check(capacityManager.getNum3DSamples() == 80U,
			"configured 3D capacity above the adaptive target is preserved");
		capacityManager.closeDevice();
	}
	XAudio2AudioManager manager(&service, &catalog);
	manager.openDevice();
	check(manager.isOpen(), "manager opens the injected device-free service");
	TheTacticalView = reinterpret_cast<View *>(static_cast<std::uintptr_t>(1));
	g_nativeAudioBaseUpdateCalls = 0;
	manager.update();
	check(g_nativeAudioBaseUpdateCalls == 1 && manager.getZoomVolume() == 0.5f,
		"manager update runs the base listener/zoom phase exactly once after service work");
	TheTacticalView = nullptr;
	check(manager.runInjectedPlaybackProbe(AsciiString("main.wav")),
		"manager submits an injected phase through its generation-reset path");
	check(engine->totalSubmitCalls == 1,
		"fake service observes one bounded manager PCM submission");

	AudioEventInfo *fixtureInfo = newInstance(AudioEventInfo);
	fixtureInfo->m_soundType = AT_SoundEffect;
	fixtureInfo->m_volume = 1.0f;
	fixtureInfo->m_volumeShift = 1.0f;
	fixtureInfo->m_minVolume = 0.0f;
	fixtureInfo->m_limit = 4;
	fixtureInfo->m_priority = AP_NORMAL;
	fixtureInfo->m_type = ST_WORLD;
	fixtureInfo->m_control = 0;
	fixtureInfo->m_loopCount = 0;
	fixtureInfo->m_minDistance = 0.0f;
	fixtureInfo->m_maxDistance = 100.0f;
	fixtureInfo->m_sounds.push_back(AsciiString("main.wav"));
	fixtureInfo->m_attackSounds.push_back(AsciiString("attack.wav"));
	fixtureInfo->m_decaySounds.push_back(AsciiString("decay.wav"));

#ifdef RTS_HAS_SKIRMISH_CADENCE
	for (bool menu : { false, true }) {
		using namespace rts::skirmish_cadence;
		const Session saved = Current();
		Current() = Session();
		struct MenuPacer {
			bool isFramesPerSecondLimitEnabled() const { return true; }
			bool isLogicTimeScaleEnabled() const { return false; }
			int getFramesPerSecondLimit() const { return 30; }
		} pacer;
		Current().fixture = !menu;
		Current().menuRequested = menu;
		auto step = [&](bool advanced) {
			if (menu) Current().menuClient(&pacer, 30, true, advanced);
			else Current().client(true, advanced);
		};
		auto repeatDisplays = [&](XAudio2AudioManager &owner) {
			// Three intervening displays at 120 Hz between 30 Hz steps.
			for (int i = 0; i < 3; ++i) {
				step(false);
				owner.update();
			}
		};

		std::unique_ptr<FakeEngine> owned = std::make_unique<FakeEngine>();
		FakeEngine *backend = owned.get();
		XAudio2AudioService audio(std::move(owned));
		XAudio2AudioManager subject(&audio, &catalog);
		subject.openDevice();

		FixtureEvent delayed(AsciiString("cadence-delayed"));
		delayed.setAudioEventInfo(fixtureInfo);
		delayed.setDelayForTest(menu ? 50.0f : 1.0f);
		const AudioHandle delayedHandle = subject.addAudioEvent(&delayed);
		if (menu) {
			// Before the shell becomes eligible, one ordinary update consumes 33 ms.
			Current().menuClient(&pacer, 30, false, false);
			subject.update();
			check(!VisualStepsActive() && subject.getPendingAudioRequestCount() == 1,
				"startup keeps the partly elapsed delay pending");
		}
		step(false);
		check(VisualStepsActive() && Active() == !menu && !AdvanceVisualStep(),
			"repeat displays use the selected shell or skirmish clock");
		FixtureEvent immediate(AsciiString("cadence-immediate"));
		immediate.setAudioEventInfo(fixtureInfo);
		const AudioHandle immediateHandle = subject.addAudioEvent(&immediate);
		TheTacticalView = reinterpret_cast<View *>(static_cast<std::uintptr_t>(1));
		const int listenerCalls = g_nativeAudioBaseUpdateCalls;
		subject.update();
		TheTacticalView = nullptr;
		check(g_nativeAudioBaseUpdateCalls == listenerCalls + 1,
			"listener work continues on a repeat display");
		check(subject.getPendingAudioRequestCount() == 1 && subject.isCurrentlyPlaying(delayedHandle)
			&& subject.isCurrentlyPlaying(immediateHandle) && backend->totalSubmitCalls == 1,
			"repeat displays admit immediate requests without consuming delayed requests");
		step(true);
		subject.update();
		check(subject.getPendingAudioRequestCount() == 1 && backend->totalSubmitCalls == 1,
			"a request remains pending on the logic step that exhausts its delay");
		repeatDisplays(subject);
		check(subject.getPendingAudioRequestCount() == 1 && backend->totalSubmitCalls == 1,
			"an exhausted request delay cannot activate on intervening displays");
		step(true);
		subject.update();
		check(subject.getPendingAudioRequestCount() == 0 && backend->totalSubmitCalls == 2,
			"a delayed request activates on the next logic step");
		subject.killAudioEventImmediately(immediateHandle);
		subject.killAudioEventImmediately(delayedHandle);

		step(false);
		FixtureEvent phased(AsciiString("cadence-phase"));
		phased.setAudioEventInfo(fixtureInfo);
		const AudioHandle phaseHandle = subject.addAudioEvent(&phased);
		subject.update();
		FakeVoice *phaseVoice = backend->lastVoice;
		check(phaseVoice && phaseVoice->submitCalls == 1
			&& subject.setPlayingDelayForTest(phaseHandle, 1.0f)
			&& phaseVoice->completeOldestBuffer(), "phase delay fixture completes its attack");
		subject.update();
		check(phaseVoice && phaseVoice->submitCalls == 1,
			"phase completion is observed without decrementing its delay on a repeat display");
		step(true);
		subject.update();
		repeatDisplays(subject);
		check(phaseVoice && phaseVoice->submitCalls == 1,
			"an exhausted phase delay remains pending between logic steps");
		step(true);
		subject.update();
		check(phaseVoice && phaseVoice->submitCalls == 2,
			"phase playback resumes on the following logic step");
		subject.killAudioEventImmediately(phaseHandle);

		AudioEventInfo *loopInfo = newInstance(AudioEventInfo);
		*loopInfo = *fixtureInfo;
		loopInfo->m_attackSounds.clear();
		loopInfo->m_decaySounds.clear();
		loopInfo->m_control = AC_LOOP;
		loopInfo->m_loopCount = 2;
		FixtureEvent loop(AsciiString("cadence-loop"));
		loop.setAudioEventInfo(loopInfo);
		step(false);
		const AudioHandle loopHandle = subject.addAudioEvent(&loop);
		subject.update();
		FakeVoice *loopVoice = backend->lastVoice;
		g_nativeAudioGeneratedDelayForTest = 1.0f;
		check(loopVoice && loopVoice->submitCalls == 1 && loopVoice->completeOldestBuffer(),
			"generated loop delay fixture completes its first buffer");
		subject.update();
		g_nativeAudioGeneratedDelayForTest = -1.0f;
		check(loopVoice && loopVoice->submitCalls == 1,
			"loop completion generates a delay without advancing it on a repeat display");
		step(true);
		subject.update();
		repeatDisplays(subject);
		check(loopVoice && loopVoice->submitCalls == 1,
			"an exhausted generated delay cannot activate on a repeat display");
		step(true);
		subject.update();
		check(loopVoice && loopVoice->submitCalls == 2,
			"generated loop playback resumes on the next logic step");
		subject.killAudioEventImmediately(loopHandle);
		if (menu) {
			FixtureEvent leaving(AsciiString("cadence-menu-exit"));
			leaving.setAudioEventInfo(fixtureInfo);
			leaving.setDelayForTest(1.0f);
			const int submissions = backend->totalSubmitCalls;
			const AudioHandle leavingHandle = subject.addAudioEvent(&leaving);
			step(true);
			subject.update();
			repeatDisplays(subject);
			check(subject.getPendingAudioRequestCount() == 1 && backend->totalSubmitCalls == submissions,
				"an exhausted delay stays held through the final shell repeats");
			Current().menuClient(&pacer, 30, false, false);
			subject.update();
			check(!VisualStepsActive() && subject.getPendingAudioRequestCount() == 0
				&& backend->totalSubmitCalls == submissions + 1,
				"leaving the shell releases the hold on the first ordinary update");
			subject.killAudioEventImmediately(leavingHandle);
		}
		subject.closeDevice();
		deleteInstance(loopInfo);

		StreamingAudioAssetSource source(120000U);
		std::unique_ptr<FakeEngine> musicOwned = std::make_unique<FakeEngine>();
		FakeEngine *musicBackend = musicOwned.get();
		XAudio2AudioService musicAudio(std::move(musicOwned));
		XAudio2AudioManager music(&musicAudio, &source);
		AudioSettings settings;
		settings.m_minVolume = 0.0f;
		settings.m_fadeAudioFrames = 3;
		music.setAudioSettingsForTest(&settings);
		music.openDevice();
		AudioEventInfo *musicInfo = newInstance(AudioEventInfo);
		*musicInfo = *fixtureInfo;
		musicInfo->m_soundType = AT_Music;
		musicInfo->m_filename = AsciiString("long.wav");
		musicInfo->m_attackSounds.clear();
		musicInfo->m_decaySounds.clear();
		FixtureEvent song(AsciiString("cadence-fade"));
		song.setAudioEventInfo(musicInfo);
		step(false);
		const AudioHandle songHandle = music.addAudioEvent(&song);
		music.update();
		FakeVoice *songVoice = musicBackend->lastVoice;
		const float initialVolume = songVoice ? songVoice->lastVolume : 0.0f;
		FixtureEvent delayedSong(AsciiString("cadence-delayed-music"));
		delayedSong.setAudioEventInfo(musicInfo);
		delayedSong.setDelayForTest(1.0f);
		const AudioHandle delayedSongHandle = music.addAudioEvent(&delayedSong);
		step(true);
		music.update();
		step(false);
		music.removeAudioEvent(AHSV_StopTheMusicFade);
		FixtureEvent thirdSong(AsciiString("cadence-third-music"));
		thirdSong.setAudioEventInfo(musicInfo);
		check(music.isCurrentlyPlaying(delayedSongHandle)
			&& music.addAudioEvent(&thirdSong) == AHSV_NoSound,
			"a held delayed track still reserves music capacity across an ordered fade");
		music.killAudioEventImmediately(delayedSongHandle);
		music.update();
		check(songVoice && songVoice->submitCalls == 2 && initialVolume > 0
			&& songVoice->lastVolume == initialVolume && songVoice->completeOldestBuffer(),
			"fade intake remains immediate while repeat displays leave its gain unchanged");
		music.update();
		check(songVoice && songVoice->submitCalls == 3 && songVoice->lastVolume == initialVolume,
			"PCM completion and replenishment continue on a repeat display");
		step(true);
		music.update();
		const float tickVolume = songVoice ? songVoice->lastVolume : 0.0f;
		repeatDisplays(music);
		check(music.isCurrentlyPlaying(songHandle) && songVoice && tickVolume > 0
			&& tickVolume < initialVolume && songVoice->lastVolume == tickVolume,
			"fade gain advances once per logic step");
		step(true);
		music.update();
		repeatDisplays(music);
		check(music.isCurrentlyPlaying(songHandle) && musicBackend->activeVoiceCount == 1,
			"repeat displays cannot retire music before the final fade step");
		step(true);
		music.update();
		repeatDisplays(music);
		check(!music.isCurrentlyPlaying(songHandle) && musicBackend->activeVoiceCount == 0,
			"fade retirement completes after the configured number of logic steps");
		music.closeDevice();
		deleteInstance(musicInfo);
		Current() = saved;
	}
#endif
	{
		std::unique_ptr<FakeEngine> pitchOwnedEngine = std::make_unique<FakeEngine>();
		FakeEngine *pitchEngine = pitchOwnedEngine.get();
		XAudio2AudioService pitchService(std::move(pitchOwnedEngine));
		XAudio2AudioManager pitchManager(&pitchService, &catalog);
		pitchManager.openDevice();
		const Real ratios[] = { 0.75f, 1.25f, 3.0f };
		for (int positional = 0; positional != 2; ++positional) {
			for (Real ratio : ratios) {
				FixtureEvent pitchEvent(AsciiString("sample-pitch"));
				pitchEvent.setAudioEventInfo(fixtureInfo);
				pitchEvent.setPitchShiftForTest(ratio);
				Coord3D position;
				position.set(1.0f, 0.0f, 0.0f);
				if (positional) pitchEvent.setPosition(&position);
				const AudioHandle pitchHandle = pitchManager.addAudioEvent(&pitchEvent);
				pitchManager.update();
				FakeVoice *pitchVoice = pitchEngine->lastVoice;
				check(pitchVoice != nullptr && pitchVoice->lastFrequencyRatio == ratio
					&& pitchVoice->maxFrequencyRatio == std::max(1.0f, ratio)
					&& pitchVoice->firstSubmitFrequencyRatioCalls == 1,
					"2D and 3D samples apply the selected pitch before their first PCM submission");
				const AudioAffect affect = positional ? AudioAffect_Sound3D : AudioAffect_Sound;
				pitchManager.pauseAudio(affect);
				pitchManager.resumeAudio(affect);
				for (int phase = 0; phase != 2; ++phase) {
					check(pitchVoice != nullptr && pitchVoice->completeOldestBuffer(),
						"pitched sample completes its attack or body phase");
					pitchManager.update();
					check(pitchVoice != nullptr && pitchVoice->lastFrequencyRatio == ratio
						&& pitchVoice->frequencyRatioCalls == 1 && pitchVoice->submitCalls == phase + 2,
						"sample pitch is retained without reapplying across phases and pause");
				}
				check(pitchVoice != nullptr && pitchVoice->completeOldestBuffer(),
					"pitched sample completes its decay phase");
				pitchManager.update();
				check(!pitchManager.isCurrentlyPlaying(pitchHandle) && pitchEngine->activeVoiceCount == 0,
					"pitched sample releases its voice at the final PCM completion");
			}
		}
		AudioEventInfo *pitchStreamInfo = newInstance(AudioEventInfo);
		*pitchStreamInfo = *fixtureInfo;
		pitchStreamInfo->m_attackSounds.clear();
		pitchStreamInfo->m_decaySounds.clear();
		pitchStreamInfo->m_filename = AsciiString("main.wav");
		pitchStreamInfo->m_control = AC_LOOP;
		pitchStreamInfo->m_loopCount = 2;
		FixtureEvent pitchLoopEvent(AsciiString("loop-pitch"));
		pitchLoopEvent.setAudioEventInfo(pitchStreamInfo);
		pitchLoopEvent.setPitchShiftForTest(0.8f);
		const AudioHandle pitchLoopHandle = pitchManager.addAudioEvent(&pitchLoopEvent);
		pitchManager.update();
		FakeVoice *pitchLoopVoice = pitchEngine->lastVoice;
		check(pitchLoopVoice != nullptr && pitchLoopVoice->completeOldestBuffer(),
			"pitched sample completes its first loop");
		pitchManager.update();
		check(pitchLoopVoice != nullptr && pitchLoopVoice->submitCalls == 2
			&& pitchLoopVoice->frequencyRatioCalls == 1 && pitchLoopVoice->lastFrequencyRatio == 0.8f,
			"a filename regenerated for a sample loop retains the event's selected pitch");
		pitchManager.killAudioEventImmediately(pitchLoopHandle);
		pitchStreamInfo->m_control = 0;
		pitchStreamInfo->m_loopCount = 0;
		for (AudioType type : { AT_Music, AT_Streaming }) {
			pitchStreamInfo->m_soundType = type;
			FixtureEvent streamEvent(AsciiString("unpitched-stream"));
			streamEvent.setAudioEventInfo(pitchStreamInfo);
			streamEvent.setPitchShiftForTest(3.0f);
			const AudioHandle streamHandle = pitchManager.addAudioEvent(&streamEvent);
			pitchManager.update();
			check(pitchEngine->lastVoice != nullptr && pitchEngine->lastVoice->frequencyRatioCalls == 0
				&& pitchEngine->lastVoice->lastFrequencyRatio == 1.0f,
				"music and speech ignore sample-only pitch shifts like Miles streams");
			pitchManager.killAudioEventImmediately(streamHandle);
		}
		deleteInstance(pitchStreamInfo);
		FixtureEvent failedPitchEvent(AsciiString("failed-pitch"));
		failedPitchEvent.setAudioEventInfo(fixtureInfo);
		failedPitchEvent.setPitchShiftForTest(1.25f);
		pitchEngine->failFrequencyRatio = TRUE;
		const int submitsBeforeFailure = pitchEngine->totalSubmitCalls;
		const AudioHandle failedPitchHandle = pitchManager.addAudioEvent(&failedPitchEvent);
		pitchManager.update();
		check(!pitchManager.isCurrentlyPlaying(failedPitchHandle) && pitchEngine->activeVoiceCount == 0
			&& pitchEngine->totalSubmitCalls == submitsBeforeFailure,
			"pitch-control failure unwinds the new voice before submitting PCM");
		pitchEngine->failFrequencyRatio = FALSE;
		failedPitchEvent.setPitchShiftForTest(0.0f);
		const AudioHandle invalidPitchHandle = pitchManager.addAudioEvent(&failedPitchEvent);
		pitchManager.update();
		check(!pitchManager.isCurrentlyPlaying(invalidPitchHandle) && pitchEngine->activeVoiceCount == 0
			&& pitchEngine->totalSubmitCalls == submitsBeforeFailure,
			"invalid zero pitch is rejected without leaving a live or silently unpitched voice");
		failedPitchEvent.setPitchShiftForTest(1.0f);
		const AudioHandle recoveredPitchHandle = pitchManager.addAudioEvent(&failedPitchEvent);
		pitchManager.update();
		check(pitchManager.isCurrentlyPlaying(recoveredPitchHandle),
			"a new sample can play after an isolated pitch-control failure");
		pitchManager.closeDevice();
	}
	{
		std::unique_ptr<FakeEngine> pendingOwnedEngine = std::make_unique<FakeEngine>();
		FakeEngine *pendingEngine = pendingOwnedEngine.get();
		XAudio2AudioService pendingService(std::move(pendingOwnedEngine));
		XAudio2AudioManager pendingManager(&pendingService, &catalog);
		pendingManager.openDevice();
		FixtureEvent pendingEvent(AsciiString("pause-before-service"));
		pendingEvent.setAudioEventInfo(fixtureInfo);
		const AudioHandle pendingHandle = pendingManager.addAudioEvent(&pendingEvent);
		pendingManager.processRequestList();
		FakeVoice *pendingVoice = pendingEngine->lastVoice;
		check(pendingVoice != nullptr && pendingVoice->submitCalls == 0
			&& pendingVoice->startCalls == 0 && pendingManager.isCurrentlyPlaying(pendingHandle),
			"pause fixture queues its first phase before native voice service");
		pendingManager.pauseAudio(AudioAffect_Sound);
		pendingManager.update();
		check(pendingVoice != nullptr && pendingVoice->submitCalls == 0
			&& pendingVoice->startCalls == 0 && !pendingVoice->playbackStarted
			&& pendingManager.isCurrentlyPlaying(pendingHandle),
			"pausing before the first service keeps pending PCM silent without losing its handle");
		pendingManager.resumeAudio(AudioAffect_Sound);
		pendingManager.update();
		check(pendingVoice != nullptr && pendingVoice->submitCalls == 1
			&& pendingVoice->startCalls + pendingVoice->resumeCalls == 1
			&& pendingVoice->playbackStarted,
			"resuming a pending phase submits it once and starts playback once");
		pendingManager.closeDevice();
	}

	AudioSettings admissionSettings;
	admissionSettings.m_minVolume = 0.5f;
	manager.setAudioSettingsForTest(&admissionSettings);
	manager.setAudioEventVolumeOverride(AsciiString("admission-muted"), 0.25f);
	AudioEventInfo *admissionInfo = newInstance(AudioEventInfo);
	*admissionInfo = *fixtureInfo;
	admissionInfo->m_audioName = AsciiString("admission-muted");
	FixtureEvent admissionEvent(AsciiString("admission-muted"));
	admissionEvent.setAudioEventInfo(admissionInfo);
	check(manager.addAudioEvent(&admissionEvent) == AHSV_Muted,
		"common admission rejects adjusted events below the configured minimum volume");
	manager.setAudioEventVolumeOverride(AsciiString("admission-muted"), -1.0f);
	manager.setOn(FALSE, AudioAffect_Sound);
	FixtureEvent disabledEvent(AsciiString("admission-disabled"));
	disabledEvent.setAudioEventInfo(fixtureInfo);
	check(manager.addAudioEvent(&disabledEvent) == AHSV_NoSound,
		"common admission honors the sound affect switch before native queueing");
	manager.setOn(TRUE, AudioAffect_Sound);
	manager.setAudioSettingsForTest(nullptr);
	deleteInstance(admissionInfo);
	AudioEventInfo *shroudedInfo = newInstance(AudioEventInfo);
	*shroudedInfo = *fixtureInfo;
	shroudedInfo->m_type = ST_WORLD | ST_SHROUDED;
	FixtureEvent shroudedEvent(AsciiString("fixture-shrouded"));
	shroudedEvent.setAudioEventInfo(shroudedInfo);
	Coord3D shroudedPosition;
	shroudedPosition.set(10.0f, 0.0f, 0.0f);
	shroudedEvent.setPosition(&shroudedPosition);
	g_nativeAudioShroudedForTest = TRUE;
	check(manager.addAudioEvent(&shroudedEvent) == AHSV_NotForLocal,
		"shrouded positional admission is culled before consuming a channel");
	g_nativeAudioShroudedForTest = FALSE;
	deleteInstance(shroudedInfo);
	FixtureEvent outOfRangeEvent(AsciiString("fixture-out-of-range"));
	outOfRangeEvent.setAudioEventInfo(fixtureInfo);
	Coord3D outOfRangePosition;
	outOfRangePosition.set(100.0f, 0.0f, 0.0f);
	outOfRangeEvent.setPosition(&outOfRangePosition);
	check(manager.addAudioEvent(&outOfRangeEvent) == AHSV_NotForLocal,
		"maximum-range positional admission is rejected before channel allocation");

	FixtureEvent delayedEvent(AsciiString("fixture-delayed"));
	delayedEvent.setAudioEventInfo(fixtureInfo);
	delayedEvent.setDelayForTest(1.0f);
	const AudioHandle delayedHandle = manager.addAudioEvent(&delayedEvent);
	check(delayedHandle != AHSV_NoSound && delayedHandle != AHSV_Error,
		"manager admits a real delayed event through common admission semantics");
	manager.update();
	check(manager.getPendingAudioRequestCount() == 1
		&& manager.isCurrentlyPlaying(delayedHandle),
		"positive residual delay remains pending while its handle stays generation-valid");
	manager.pauseAudio(AudioAffect_Sound);
	check(manager.getPendingAudioRequestCount() == 1 && manager.isCurrentlyPlaying(delayedHandle),
		"pausing one affect preserves its pending request for resume");

	Coord3D positionalPosition;
	positionalPosition.set(10.0f, 0.0f, 0.0f);
	FixtureEvent positionalEvent(AsciiString("fixture-positional"));
	positionalEvent.setAudioEventInfo(fixtureInfo);
	positionalEvent.setPosition(&positionalPosition);
	const AudioHandle positionalHandle = manager.addAudioEvent(&positionalEvent);
	manager.update();
	check(positionalHandle != AHSV_NoSound && manager.getPendingAudioRequestCount() == 1
		&& manager.getActiveAudioCount() == 1,
		"unrelated positional request is not deleted by a sound pause");
	check(delayedEvent.getPlayingAudioIndex() >= 0,
		"common admission updates the caller event's selected sound index");
	FakeVoice *positionalVoice = engine->lastVoice;
	check(positionalVoice != nullptr && positionalVoice->submitCalls == 1
		&& positionalVoice->startCalls == 1 && positionalVoice->firstSubmitVolumeCalls > 0
		&& positionalVoice->firstSubmitMatrixCalls > 0,
		"first update submits and starts a positional phase only after gain and spatial controls");
	manager.update();
	manager.pauseAudio(AudioAffect_Sound3D);
	manager.resumeAudio(AudioAffect_Sound);
	manager.update();
	FakeVoice *delayedVoice = engine->lastVoice;
	manager.update();
	check(delayedVoice != nullptr && delayedVoice->submitCalls >= 1
		&& manager.getActiveAudioCount() == 2
		&& manager.isCurrentlyPlaying(delayedHandle),
		"resumed delayed event submits its attack phase while the 3D event stays paused");

	const int pausedSubmitCalls = positionalVoice == nullptr ? 0 : positionalVoice->submitCalls;
	check(positionalVoice != nullptr && positionalVoice->completeLastBuffer(),
		"fake backend publishes completion for a paused positional phase");
	manager.update();
	check(manager.getActiveAudioCount() == 2 && manager.isCurrentlyPlaying(positionalHandle)
		&& positionalVoice->submitCalls == pausedSubmitCalls,
		"paused records do not advance phases on completion");
	manager.resumeAudio(AudioAffect_Sound3D);
	manager.update();
	check(positionalVoice->submitCalls == 2,
		"resuming the exact affect submits the next phase in that same update");

	check(delayedVoice->completeLastBuffer(), "fake backend completes the attack phase");
	manager.update();
	check(delayedVoice->submitCalls == 2,
		"manager submits the main phase in the update that observes attack completion");
	check(delayedVoice->completeLastBuffer(), "fake backend completes the main phase");
	manager.update();
	check(delayedVoice->submitCalls == 3,
		"manager submits the decay phase in the update that observes main completion");
	check(delayedVoice->completeLastBuffer(), "fake backend completes the decay phase");
	manager.update();
	check(!manager.isCurrentlyPlaying(delayedHandle) && manager.getActiveAudioCount() == 1,
		"completed handle is no longer reported as playing");

	AudioEventInfo *longInfo = newInstance(AudioEventInfo);
	*longInfo = *fixtureInfo;
	longInfo->m_attackSounds.clear();
	longInfo->m_decaySounds.clear();
	longInfo->m_sounds.clear();
	longInfo->m_sounds.push_back(AsciiString("long.wav"));
	FixtureEvent longEvent(AsciiString("fixture-long"));
	longEvent.setAudioEventInfo(longInfo);
	const AudioHandle longHandle = manager.addAudioEvent(&longEvent);
	manager.update();
	manager.update();
	FakeVoice *longVoice = engine->lastVoice;
	check(longVoice != nullptr && longVoice->submitCalls == 2,
		"duration-only long asset starts with two bounded PCM chunks");
	check(longVoice->completeOldestBuffer(), "fake backend completes the oldest long-asset chunk");
	manager.update();
	check(longVoice->submitCalls == 3,
		"oldest completion deterministically refills the low-water queue");
	manager.stopAudio(AudioAffect_Sound);
	manager.update();
	check(!manager.isCurrentlyPlaying(longHandle),
		"stopping the long asset clears its generation-aware handle state");
	deleteInstance(longInfo);

	StreamingAudioAssetSource streamingSource(120000U);
	std::unique_ptr<FakeEngine> streamingOwnedEngine = std::make_unique<FakeEngine>();
	FakeEngine *streamingEngine = streamingOwnedEngine.get();
	XAudio2AudioService streamingService(std::move(streamingOwnedEngine));
	XAudio2AudioManager streamingManager(&streamingService, &streamingSource);
	streamingManager.openDevice();
	AudioEventInfo *streamingInfo = newInstance(AudioEventInfo);
	*streamingInfo = *fixtureInfo;
	streamingInfo->m_attackSounds.clear();
	streamingInfo->m_decaySounds.clear();
	streamingInfo->m_sounds.clear();
	streamingInfo->m_sounds.push_back(AsciiString("stream.wav"));
	FixtureEvent streamingEvent(AsciiString("fixture-stream"));
	streamingEvent.setAudioEventInfo(streamingInfo);
	const AudioHandle streamingHandle = streamingManager.addAudioEvent(&streamingEvent);
	streamingManager.update();
	streamingManager.update();
	FakeVoice *streamingVoice = streamingEngine->lastVoice;
	check(streamingVoice != nullptr && streamingVoice->submitCalls == 2
		&& streamingSource.openStreamCalls == 1
		&& streamingSource.destroyedStreamCount == 0
		&& streamingSource.decodePcmCalls == 0 && streamingSource.decodePcmAtCalls == 0
		&& streamingSource.readStarts.size() == 2
		&& streamingSource.readStarts[0] == 0U
		&& streamingSource.readStarts[1] == 48000U
		&& streamingSource.readBounds[0] == 48000U
		&& streamingSource.readBounds[1] == 48000U,
		"long playback opens one sequential PCM stream and prequeues its first two chunks");
	check(streamingVoice != nullptr && streamingVoice->completeOldestBuffer(),
		"streaming fixture completes its oldest queued chunk");
	streamingManager.update();
	check(streamingVoice != nullptr && streamingVoice->submitCalls == 3
		&& streamingSource.readStarts.size() == 3
		&& streamingSource.readStarts[2] == 96000U
		&& streamingSource.destroyedStreamCount == 1
		&& streamingManager.isCurrentlyPlaying(streamingHandle)
		&& streamingSource.decodePcmCalls == 0 && streamingSource.decodePcmAtCalls == 0,
		"final accepted SFX chunk releases its source while queued playback remains active");
	streamingManager.stopAudio(AudioAffect_Sound);
	streamingManager.update();
	check(!streamingManager.isCurrentlyPlaying(streamingHandle),
		"stopping streaming playback releases its stream-backed handle");
	streamingManager.closeDevice();
	deleteInstance(streamingInfo);

	StreamingAudioAssetSource shortSource(96000U);
	std::unique_ptr<FakeEngine> shortOwnedEngine = std::make_unique<FakeEngine>();
	FakeEngine *shortEngine = shortOwnedEngine.get();
	XAudio2AudioService shortService(std::move(shortOwnedEngine));
	XAudio2AudioManager shortManager(&shortService, &shortSource);
	shortManager.openDevice();
	AudioEventInfo *shortInfo = newInstance(AudioEventInfo);
	*shortInfo = *fixtureInfo;
	shortInfo->m_attackSounds.clear();
	shortInfo->m_decaySounds.clear();
	shortInfo->m_sounds.clear();
	shortInfo->m_sounds.push_back(AsciiString("short-stream.wav"));
	FixtureEvent firstShortEvent(AsciiString("first-short-stream"));
	FixtureEvent secondShortEvent(AsciiString("second-short-stream"));
	firstShortEvent.setAudioEventInfo(shortInfo);
	secondShortEvent.setAudioEventInfo(shortInfo);
	const AudioHandle firstShortHandle = shortManager.addAudioEvent(&firstShortEvent);
	const AudioHandle secondShortHandle = shortManager.addAudioEvent(&secondShortEvent);
	shortManager.update();
	shortManager.update();
	check(shortManager.isCurrentlyPlaying(firstShortHandle)
		&& shortManager.isCurrentlyPlaying(secondShortHandle)
		&& shortSource.openStreamCalls == 2 && shortSource.destroyedStreamCount == 2
		&& shortEngine->voices.size() == 2U
		&& shortEngine->voices[0]->submittedAudio.size() == 2U
		&& shortEngine->voices[1]->submittedAudio.size() == 2U,
		"concurrent two-second SFX release independent sources after two accepted prequeue chunks");
	shortManager.pauseAudio(AudioAffect_Sound);
	shortManager.resumeAudio(AudioAffect_Sound);
	check(shortSource.openStreamCalls == 2 && shortSource.destroyedStreamCount == 2
		&& shortManager.isCurrentlyPlaying(firstShortHandle)
		&& shortManager.isCurrentlyPlaying(secondShortHandle),
		"pause and resume keep queued SFX playback without reopening released streams");
	for (int chunk = 0; chunk != 2; ++chunk) {
		check(shortEngine->voices[0]->completeOldestBuffer()
			&& shortEngine->voices[1]->completeOldestBuffer(),
			"both concurrent SFX voices complete their own accepted chunks");
		shortManager.update();
	}
	check(!shortManager.isCurrentlyPlaying(firstShortHandle)
		&& !shortManager.isCurrentlyPlaying(secondShortHandle)
		&& shortSource.openStreamCalls == 2,
		"concurrent SFX finish without reading or reopening released sources");
	shortInfo->m_control = AC_LOOP;
	shortInfo->m_loopCount = 2;
	FixtureEvent shortLoopEvent(AsciiString("short-loop-stream"));
	shortLoopEvent.setAudioEventInfo(shortInfo);
	const AudioHandle shortLoopHandle = shortManager.addAudioEvent(&shortLoopEvent);
	shortManager.update();
	shortManager.update();
	check(shortManager.isCurrentlyPlaying(shortLoopHandle)
		&& shortSource.openStreamCalls == 3 && shortSource.destroyedStreamCount == 3,
		"first loop opens and releases its fully queued SFX stream");
	FakeVoice *shortLoopVoice = shortEngine->lastVoice;
	check(shortLoopVoice != nullptr && shortLoopVoice->completeOldestBuffer(),
		"loop completes its first queued chunk");
	shortManager.update();
	check(shortLoopVoice != nullptr && shortLoopVoice->completeOldestBuffer(),
		"loop completes its second queued chunk");
	shortManager.update();
	check(shortManager.isCurrentlyPlaying(shortLoopHandle)
		&& shortSource.openStreamCalls == 4 && shortSource.destroyedStreamCount == 4,
		"next loop reopens and independently releases the newly accepted SFX stream");
	shortManager.closeDevice();
	deleteInstance(shortInfo);

	StreamingAudioAssetSource speechSource(96000U);
	std::unique_ptr<FakeEngine> speechOwnedEngine = std::make_unique<FakeEngine>();
	XAudio2AudioService speechService(std::move(speechOwnedEngine));
	XAudio2AudioManager speechManager(&speechService, &speechSource);
	speechManager.openDevice();
	AudioEventInfo *earlySpeechInfo = newInstance(AudioEventInfo);
	*earlySpeechInfo = *fixtureInfo;
	earlySpeechInfo->m_soundType = AT_Streaming;
	earlySpeechInfo->m_attackSounds.clear();
	earlySpeechInfo->m_decaySounds.clear();
	earlySpeechInfo->m_sounds.clear();
	earlySpeechInfo->m_sounds.push_back(AsciiString("speech-stream.wav"));
	earlySpeechInfo->m_filename = AsciiString("speech-stream.wav");
	FixtureEvent speechEvent(AsciiString("speech-stream"));
	speechEvent.setAudioEventInfo(earlySpeechInfo);
	const AudioHandle speechHandle = speechManager.addAudioEvent(&speechEvent);
	speechManager.update();
	speechManager.update();
	check(speechManager.isCurrentlyPlaying(speechHandle)
		&& speechSource.openStreamCalls == 1 && speechSource.destroyedStreamCount == 0,
		"fully queued speech retains its stream until playback ends");
	speechManager.killAudioEventImmediately(speechHandle);
	AudioEventInfo *earlyMusicInfo = newInstance(AudioEventInfo);
	*earlyMusicInfo = *earlySpeechInfo;
	earlyMusicInfo->m_audioName = AsciiString("early-unpin-music");
	earlyMusicInfo->m_soundType = AT_Music;
	earlyMusicInfo->m_filename = AsciiString("music-stream.wav");
	FixtureEvent earlyMusicEvent(AsciiString("early-unpin-music"));
	earlyMusicEvent.setAudioEventInfo(earlyMusicInfo);
	speechManager.addTrackName(AsciiString("early-unpin-music"));
	speechManager.setActiveMusicTrackForTest(AsciiString("early-unpin-music"));
	const AudioHandle earlyMusicHandle = speechManager.addAudioEvent(&earlyMusicEvent);
	speechManager.update();
	speechManager.update();
	check(speechManager.isCurrentlyPlaying(earlyMusicHandle)
		&& speechSource.openStreamCalls == 2 && speechSource.destroyedStreamCount == 1,
		"fully queued music retains its stream while only completed speech was released");
	speechManager.closeDevice();
	deleteInstance(earlyMusicInfo);
	deleteInstance(earlySpeechInfo);

	StreamingAudioAssetSource unknownDurationSource(1200U, 0.0f, TRUE);
	std::unique_ptr<FakeEngine> unknownDurationOwnedEngine = std::make_unique<FakeEngine>();
	FakeEngine *unknownDurationEngine = unknownDurationOwnedEngine.get();
	XAudio2AudioService unknownDurationService(std::move(unknownDurationOwnedEngine));
	XAudio2AudioManager unknownDurationManager(&unknownDurationService, &unknownDurationSource);
	unknownDurationManager.openDevice();
	AudioEventInfo *unknownDurationInfo = newInstance(AudioEventInfo);
	*unknownDurationInfo = *fixtureInfo;
	unknownDurationInfo->m_attackSounds.clear();
	unknownDurationInfo->m_decaySounds.clear();
	unknownDurationInfo->m_sounds.clear();
	unknownDurationInfo->m_sounds.push_back(AsciiString("unknown-duration.wav"));
	FixtureEvent unknownDurationEvent(AsciiString("fixture-unknown-duration"));
	unknownDurationEvent.setAudioEventInfo(unknownDurationInfo);
	const AudioHandle unknownDurationHandle = unknownDurationManager.addAudioEvent(
		&unknownDurationEvent);
	unknownDurationManager.update();
	unknownDurationManager.update();
	FakeVoice *unknownDurationVoice = unknownDurationEngine->lastVoice;
	check(unknownDurationVoice != nullptr && unknownDurationVoice->submitCalls == 1
		&& unknownDurationManager.isCurrentlyPlaying(unknownDurationHandle),
		"metadata-free streams start and derive their duration from decoder EOF");
	check(unknownDurationVoice != nullptr && unknownDurationVoice->completeOldestBuffer(),
		"metadata-free stream fixture completes its decoded buffer");
	unknownDurationManager.update();
	check(!unknownDurationManager.isCurrentlyPlaying(unknownDurationHandle),
		"metadata-free streams finish after the final queued buffer completes");
	unknownDurationManager.closeDevice();
	deleteInstance(unknownDurationInfo);

	StreamingAudioAssetSource quantizedDurationSource(48025U);
	std::unique_ptr<FakeEngine> quantizedOwnedEngine = std::make_unique<FakeEngine>();
	FakeEngine *quantizedEngine = quantizedOwnedEngine.get();
	XAudio2AudioService quantizedService(std::move(quantizedOwnedEngine));
	XAudio2AudioManager quantizedManager(&quantizedService, &quantizedDurationSource);
	quantizedManager.openDevice();
	AudioEventInfo *quantizedInfo = newInstance(AudioEventInfo);
	*quantizedInfo = *fixtureInfo;
	quantizedInfo->m_attackSounds.clear();
	quantizedInfo->m_decaySounds.clear();
	quantizedInfo->m_sounds.clear();
	quantizedInfo->m_sounds.push_back(AsciiString("quantized-duration.wav"));
	FixtureEvent quantizedEvent(AsciiString("fixture-quantized-duration"));
	quantizedEvent.setAudioEventInfo(quantizedInfo);
	const AudioHandle quantizedHandle = quantizedManager.addAudioEvent(&quantizedEvent);
	quantizedManager.update();
	quantizedManager.update();
	FakeVoice *quantizedVoice = quantizedEngine->lastVoice;
	check(quantizedVoice != nullptr && quantizedVoice->submitCalls == 2
		&& quantizedDurationSource.readBounds.size() == 2U
		&& quantizedDurationSource.readBounds[0] == 48000U
		&& quantizedDurationSource.readBounds[1] == 48000U,
		"stream playback reads through decoder EOF instead of treating rounded duration as exact");
	check(quantizedVoice->completeOldestBuffer(),
		"quantized-duration fixture completes its first buffer");
	quantizedManager.update();
	check(quantizedManager.isCurrentlyPlaying(quantizedHandle)
		&& quantizedDurationSource.readStarts.size() == 2U,
		"quantized duration does not trigger a false EOF read failure");
	quantizedManager.stopAudio(AudioAffect_Sound);
	quantizedManager.update();
	quantizedManager.closeDevice();
	deleteInstance(quantizedInfo);

	StreamingAudioAssetSource emptyStreamSource(0U, 1000.0f);
	std::unique_ptr<FakeEngine> emptyOwnedEngine = std::make_unique<FakeEngine>();
	XAudio2AudioService emptyService(std::move(emptyOwnedEngine));
	XAudio2AudioManager emptyManager(&emptyService, &emptyStreamSource);
	emptyManager.openDevice();
	AudioEventInfo *emptyInfo = newInstance(AudioEventInfo);
	*emptyInfo = *fixtureInfo;
	emptyInfo->m_attackSounds.clear();
	emptyInfo->m_decaySounds.clear();
	emptyInfo->m_sounds.clear();
	emptyInfo->m_sounds.push_back(AsciiString("empty-stream.wav"));
	FixtureEvent emptyEvent(AsciiString("fixture-empty-stream"));
	emptyEvent.setAudioEventInfo(emptyInfo);
	const AudioHandle emptyHandle = emptyManager.addAudioEvent(&emptyEvent);
	emptyManager.update();
	emptyManager.update();
	check(!emptyManager.isCurrentlyPlaying(emptyHandle)
		&& emptyStreamSource.readStarts.size() == 1U,
		"positive-duration streams that end before PCM fail instead of completing silently");
	emptyManager.closeDevice();
	deleteInstance(emptyInfo);

	BoundedRangeAudioAssetSource rangedSource(120000U);
	std::unique_ptr<FakeEngine> rangedOwnedEngine = std::make_unique<FakeEngine>();
	FakeEngine *rangedEngine = rangedOwnedEngine.get();
	XAudio2AudioService rangedService(std::move(rangedOwnedEngine));
	XAudio2AudioManager rangedManager(&rangedService, &rangedSource);
	rangedManager.openDevice();
	AudioEventInfo *rangedInfo = newInstance(AudioEventInfo);
	*rangedInfo = *fixtureInfo;
	rangedInfo->m_attackSounds.clear();
	rangedInfo->m_decaySounds.clear();
	rangedInfo->m_sounds.clear();
	rangedInfo->m_sounds.push_back(AsciiString("ranged.wav"));
	FixtureEvent rangedEvent(AsciiString("fixture-ranged"));
	rangedEvent.setAudioEventInfo(rangedInfo);
	const AudioHandle rangedHandle = rangedManager.addAudioEvent(&rangedEvent);
	rangedManager.update();
	rangedManager.update();
	FakeVoice *rangedVoice = rangedEngine->lastVoice;
	check(rangedVoice != nullptr && rangedVoice->submitCalls == 2
		&& rangedManager.isCurrentlyPlaying(rangedHandle)
		&& rangedSource.decodePcmBounds.empty()
		&& rangedSource.decodeStarts.size() == 3U
		&& rangedSource.decodeStarts[0] == 0U
		&& rangedSource.decodeStarts[1] == 0U
		&& rangedSource.decodeStarts[2] == 48000U
		&& rangedVoice->submittedAudio.size() == 2U
		&& readEncodedFrame(rangedVoice->submittedAudio[0]) == 0U
		&& readEncodedFrame(rangedVoice->submittedAudio[1]) == 48000U,
		"bounded range sources keep using their efficient chunk decoder when stream opening fails");
	check(rangedVoice != nullptr && rangedVoice->completeOldestBuffer(),
		"bounded range fixture completes its oldest queued chunk");
	rangedManager.update();
	check(rangedVoice != nullptr && rangedVoice->submitCalls == 3
		&& rangedSource.decodeStarts.size() == 4U
		&& rangedSource.decodeStarts[3] == 96000U
		&& rangedVoice->submittedAudio.size() == 3U
		&& readEncodedFrame(rangedVoice->submittedAudio[2]) == 96000U,
		"bounded range playback continues without an oversized full-source decode");
	rangedManager.stopAudio(AudioAffect_Sound);
	rangedManager.update();
	rangedManager.closeDevice();
	deleteInstance(rangedInfo);

	LegacyAudioAssetSource legacySource(120000U);
	std::unique_ptr<FakeEngine> legacyOwnedEngine = std::make_unique<FakeEngine>();
	FakeEngine *legacyEngine = legacyOwnedEngine.get();
	XAudio2AudioService legacyService(std::move(legacyOwnedEngine));
	XAudio2AudioManager legacyManager(&legacyService, &legacySource);
	legacyManager.openDevice();
	AudioEventInfo *legacyInfo = newInstance(AudioEventInfo);
	*legacyInfo = *fixtureInfo;
	legacyInfo->m_attackSounds.clear();
	legacyInfo->m_decaySounds.clear();
	legacyInfo->m_sounds.clear();
	legacyInfo->m_sounds.push_back(AsciiString("legacy.wav"));
	FixtureEvent legacyEvent(AsciiString("fixture-legacy"));
	legacyEvent.setAudioEventInfo(legacyInfo);
	const AudioHandle legacyHandle = legacyManager.addAudioEvent(&legacyEvent);
	legacyManager.update();
	legacyManager.update();
	FakeVoice *legacyVoice = legacyEngine->lastVoice;
	check(legacyVoice != nullptr && legacyVoice->submitCalls == 2
		&& legacyManager.isCurrentlyPlaying(legacyHandle)
		&& legacySource.decodeBounds.size() == 2U
		&& legacySource.decodeBounds[0] == 1U
		&& legacySource.decodeBounds[1] == 120000U
		&& legacyVoice->submittedAudio.size() == 2U
		&& legacyVoice->submittedAudio[0].size() == 48000U * 4U
		&& legacyVoice->submittedAudio[1].size() == 48000U * 4U
		&& readEncodedFrame(legacyVoice->submittedAudio[0]) == 0U
		&& readEncodedFrame(legacyVoice->submittedAudio[1]) == 48000U,
		"legacy playback materializes one bounded phase instead of decoding growing prefixes");
	check(legacyVoice != nullptr && legacyVoice->completeOldestBuffer(),
		"legacy buffered fixture completes its oldest queued chunk");
	legacyManager.update();
	check(legacyVoice != nullptr && legacyVoice->submitCalls == 3
		&& legacySource.decodeBounds.size() == 2U
		&& legacyVoice->submittedAudio.size() == 3U
		&& legacyVoice->submittedAudio[2].size() == 24000U * 4U
		&& readEncodedFrame(legacyVoice->submittedAudio[2]) == 96000U,
		"legacy buffered completion reuses the phase without another source decode");
	LegacyAudioAssetSource replacementLegacySource(96000U);
	legacyManager.setAssetSource(&replacementLegacySource);
	check(legacyManager.getActiveAudioCount() == 0
		&& !legacyManager.isCurrentlyPlaying(legacyHandle)
		&& legacySource.decodeBounds.size() == 2U,
		"replacing the source releases an active compatibility buffer without another decode");
	FixtureEvent replacementLegacyEvent(AsciiString("fixture-replacement-legacy"));
	replacementLegacyEvent.setAudioEventInfo(legacyInfo);
	const AudioHandle replacementLegacyHandle = legacyManager.addAudioEvent(&replacementLegacyEvent);
	legacyManager.update();
	legacyManager.update();
	check(legacyManager.isCurrentlyPlaying(replacementLegacyHandle)
		&& replacementLegacySource.decodeBounds.size() == 2U
		&& replacementLegacySource.decodeBounds[0] == 1U
		&& replacementLegacySource.decodeBounds[1] == 96000U,
		"legacy admission resumes with a fresh bounded buffer after source replacement");
	legacyManager.closeDevice();
	deleteInstance(legacyInfo);

	LegacyAudioAssetSource oversizedLegacySource(19200000U, FALSE);
	std::unique_ptr<FakeEngine> oversizedOwnedEngine = std::make_unique<FakeEngine>();
	FakeEngine *oversizedEngine = oversizedOwnedEngine.get();
	XAudio2AudioService oversizedService(std::move(oversizedOwnedEngine));
	XAudio2AudioManager oversizedManager(&oversizedService, &oversizedLegacySource);
	oversizedManager.openDevice();
	AudioEventInfo *oversizedInfo = newInstance(AudioEventInfo);
	*oversizedInfo = *fixtureInfo;
	oversizedInfo->m_attackSounds.clear();
	oversizedInfo->m_decaySounds.clear();
	oversizedInfo->m_sounds.clear();
	oversizedInfo->m_sounds.push_back(AsciiString("oversized-legacy.wav"));
	FixtureEvent oversizedEvent(AsciiString("fixture-oversized-legacy"));
	oversizedEvent.setAudioEventInfo(oversizedInfo);
	const AudioHandle oversizedHandle = oversizedManager.addAudioEvent(&oversizedEvent);
	oversizedManager.update();
	check(!oversizedManager.isCurrentlyPlaying(oversizedHandle),
		"oversized legacy playback releases its admitted handle");
	check(oversizedEngine->lastVoice == nullptr,
		"oversized legacy playback fails before creating a voice");
	check(oversizedLegacySource.decodeBounds.size() == 1U
		&& oversizedLegacySource.decodeBounds[0] == 1U,
		"oversized legacy playback performs only its bounded format probe");
	oversizedManager.closeDevice();
	deleteInstance(oversizedInfo);

	check(NativeAudioCompatibility::canBufferPcm(16777216U, 2U),
		"legacy compatibility admission accepts an exact 64 MiB stereo PCM phase");
	check(!NativeAudioCompatibility::canBufferPcm(16777217U, 2U),
		"legacy compatibility admission rejects the first frame beyond 64 MiB");

	LegacyAudioAssetSource malformedLegacySource(120000U, FALSE, 44100U, 2U);
	std::unique_ptr<FakeEngine> malformedOwnedEngine = std::make_unique<FakeEngine>();
	FakeEngine *malformedEngine = malformedOwnedEngine.get();
	XAudio2AudioService malformedService(std::move(malformedOwnedEngine));
	XAudio2AudioManager malformedManager(&malformedService, &malformedLegacySource);
	malformedManager.openDevice();
	AudioEventInfo *malformedInfo = newInstance(AudioEventInfo);
	*malformedInfo = *fixtureInfo;
	malformedInfo->m_attackSounds.clear();
	malformedInfo->m_decaySounds.clear();
	malformedInfo->m_sounds.clear();
	malformedInfo->m_sounds.push_back(AsciiString("malformed-legacy.wav"));
	FixtureEvent malformedEvent(AsciiString("fixture-malformed-legacy"));
	malformedEvent.setAudioEventInfo(malformedInfo);
	const AudioHandle malformedHandle = malformedManager.addAudioEvent(&malformedEvent);
	malformedManager.update();
	check(!malformedManager.isCurrentlyPlaying(malformedHandle)
		&& malformedEngine->lastVoice == nullptr
		&& malformedLegacySource.decodeBounds.size() == 1U
		&& malformedLegacySource.decodeBounds[0] == 1U,
		"non-shipping legacy PCM fails after its probe and before phase materialization");
	malformedManager.closeDevice();
	deleteInstance(malformedInfo);

	LegacyAudioAssetSource budgetedLegacySource(10000000U);
	std::unique_ptr<FakeEngine> budgetOwnedEngine = std::make_unique<FakeEngine>();
	XAudio2AudioService budgetService(std::move(budgetOwnedEngine));
	XAudio2AudioManager budgetManager(&budgetService, &budgetedLegacySource);
	budgetManager.openDevice();
	AudioEventInfo *budgetInfo = newInstance(AudioEventInfo);
	*budgetInfo = *fixtureInfo;
	budgetInfo->m_attackSounds.clear();
	budgetInfo->m_decaySounds.clear();
	budgetInfo->m_sounds.clear();
	budgetInfo->m_sounds.push_back(AsciiString("budgeted-legacy.wav"));
	FixtureEvent firstBudgetEvent(AsciiString("fixture-budgeted-legacy-first"));
	firstBudgetEvent.setAudioEventInfo(budgetInfo);
	const AudioHandle firstBudgetHandle = budgetManager.addAudioEvent(&firstBudgetEvent);
	budgetManager.update();
	budgetManager.update();
	FixtureEvent secondBudgetEvent(AsciiString("fixture-budgeted-legacy-second"));
	secondBudgetEvent.setAudioEventInfo(budgetInfo);
	const AudioHandle secondBudgetHandle = budgetManager.addAudioEvent(&secondBudgetEvent);
	budgetManager.update();
	check(budgetManager.isCurrentlyPlaying(firstBudgetHandle)
		&& !budgetManager.isCurrentlyPlaying(secondBudgetHandle)
		&& budgetManager.getActiveAudioCount() == 1U
		&& budgetedLegacySource.decodeBounds.size() == 3U
		&& budgetedLegacySource.decodeBounds[0] == 1U
		&& budgetedLegacySource.decodeBounds[1] == 10000000U
		&& budgetedLegacySource.decodeBounds[2] == 1U,
		"legacy compatibility buffers share one aggregate 64 MiB manager budget");
	budgetManager.closeDevice();
	deleteInstance(budgetInfo);

	AudioEventInfo *simpleInfo = newInstance(AudioEventInfo);
	*simpleInfo = *fixtureInfo;
	simpleInfo->m_attackSounds.clear();
	simpleInfo->m_decaySounds.clear();
	simpleInfo->m_sounds.clear();
	simpleInfo->m_sounds.push_back(AsciiString("decay.wav"));
	FixtureEvent closeEvent(AsciiString("fixture-close"));
	closeEvent.setAudioEventInfo(simpleInfo);
	const AudioHandle closeHandle = manager.addAudioEvent(&closeEvent);
	manager.update();
	manager.update();
	check(manager.isCurrentlyPlaying(closeHandle),
		"file-close fixture is active before its identity is closed");
	manager.closeAnySamplesUsingFile(catalog.getFileIdentity(AsciiString("decay.wav")));
	manager.update();
	check(!manager.isCurrentlyPlaying(closeHandle) && manager.isCurrentlyPlaying(positionalHandle),
		"closeAnySamplesUsingFile stops only records using the matching identity");
	manager.stopAudio(AudioAffect_Sound);
	manager.update();
	check(manager.isCurrentlyPlaying(positionalHandle),
		"sound stop does not affect the still-playing positional record");
	manager.stopAudio(AudioAffect_Sound3D);
	manager.update();
	check(!manager.isCurrentlyPlaying(positionalHandle) && manager.getActiveAudioCount() == 0,
		"3D stop removes the remaining positional record");
	deleteInstance(simpleInfo);

	manager.setChannelLimitsForTest(1U, 1U, 1U);
	AudioEventInfo *lowInfo = newInstance(AudioEventInfo);
	*lowInfo = *fixtureInfo;
	lowInfo->m_attackSounds.clear();
	lowInfo->m_decaySounds.clear();
	lowInfo->m_sounds.clear();
	lowInfo->m_sounds.push_back(AsciiString("main.wav"));
	lowInfo->m_limit = 0;
	lowInfo->m_priority = AP_LOW;
	FixtureEvent lowPriorityEvent(AsciiString("policy-low"));
	lowPriorityEvent.setAudioEventInfo(lowInfo);
	const AudioHandle lowPriorityHandle = manager.addAudioEvent(&lowPriorityEvent);
	manager.update();
	check(manager.isCurrentlyPlaying(lowPriorityHandle),
		"configured channel policy admits the first low-priority event");

	AudioEventInfo *highInfo = newInstance(AudioEventInfo);
	*highInfo = *lowInfo;
	highInfo->m_priority = AP_HIGH;
	FixtureEvent highPriorityEvent(AsciiString("policy-high"));
	highPriorityEvent.setAudioEventInfo(highInfo);
	check(lowPriorityEvent.getAudioPriority() == AP_NORMAL
		&& highPriorityEvent.getAudioPriority() == AP_NORMAL
		&& manager.isPlayingLowerPriority(&highPriorityEvent),
		"replacement admission uses INI priorities while event runtime priorities remain at defaults");
	const AudioHandle highPriorityHandle = manager.addAudioEvent(&highPriorityEvent);
	manager.update();
	check(manager.isCurrentlyPlaying(highPriorityHandle)
		&& !manager.isCurrentlyPlaying(lowPriorityHandle),
		"configured channel policy replaces a lower-INI-priority event without a runtime override");
	manager.stopAudio(AudioAffect_Sound);
	manager.update();

	AudioEventInfo *protectedInfo = newInstance(AudioEventInfo);
	*protectedInfo = *lowInfo;
	FixtureEvent protectedEvent(AsciiString("policy-protected"));
	protectedEvent.setAudioEventInfo(protectedInfo);
	protectedEvent.setUninterruptible(TRUE);
	const AudioHandle protectedHandle = manager.addAudioEvent(&protectedEvent);
	manager.update();
	FixtureEvent blockedEvent(AsciiString("policy-blocked"));
	blockedEvent.setAudioEventInfo(highInfo);
	const AudioHandle blockedHandle = manager.addAudioEvent(&blockedEvent);
	manager.update();
	check(manager.isCurrentlyPlaying(protectedHandle) && !manager.isCurrentlyPlaying(blockedHandle),
		"protected uninterruptible events cannot be replaced by priority policy");
	manager.stopAudio(AudioAffect_Sound);
	manager.update();

	AudioEventInfo *objectInfo = newInstance(AudioEventInfo);
	*objectInfo = *lowInfo;
	objectInfo->m_type = ST_WORLD | ST_VOICE;
	FixtureEvent objectVoiceEvent(AsciiString("policy-object-voice"));
	objectVoiceEvent.setAudioEventInfo(objectInfo);
	objectVoiceEvent.setObjectID(static_cast<ObjectID>(42U));
	const AudioHandle objectVoiceHandle = manager.addAudioEvent(&objectVoiceEvent);
	manager.update();
	check(manager.isCurrentlyPlaying(objectVoiceHandle) && manager.isObjectPlayingVoice(42U),
		"configured object voice query reports the active voice record");
	FixtureEvent voiceReplacement(AsciiString("policy-voice-replacement"));
	voiceReplacement.setAudioEventInfo(highInfo);
	Coord3D voiceReplacementPosition;
	voiceReplacementPosition.set(12.0f, 0.0f, 0.0f);
	voiceReplacement.setPosition(&voiceReplacementPosition);
	const AudioHandle voiceReplacementHandle = manager.addAudioEvent(&voiceReplacement);
	manager.update();
	check(manager.isCurrentlyPlaying(objectVoiceHandle)
		&& !manager.isCurrentlyPlaying(voiceReplacementHandle),
		"configured 3D policy protects voice channels from priority replacement");
	manager.stopAudio(AudioAffect_Sound3D);
	manager.update();

	AudioEventInfo *criticalInfo = newInstance(AudioEventInfo);
	*criticalInfo = *lowInfo;
	criticalInfo->m_priority = AP_CRITICAL;
	FixtureEvent criticalEvent(AsciiString("policy-critical"));
	criticalEvent.setAudioEventInfo(criticalInfo);
	criticalEvent.setPosition(&voiceReplacementPosition);
	const AudioHandle criticalHandle = manager.addAudioEvent(&criticalEvent);
	manager.update();
	AudioEventInfo *interruptInfo = newInstance(AudioEventInfo);
	*interruptInfo = *criticalInfo;
	interruptInfo->m_control = AC_INTERRUPT;
	FixtureEvent criticalInterrupt(AsciiString("policy-critical-interrupt"));
	criticalInterrupt.setAudioEventInfo(interruptInfo);
	criticalInterrupt.setPosition(&voiceReplacementPosition);
	check(criticalEvent.getAudioPriority() == AP_NORMAL
		&& !manager.isPlayingLowerPriority(&criticalInterrupt),
		"INI-critical positional audio is not an eligible interrupt victim");
	const AudioHandle criticalInterruptHandle = manager.addAudioEvent(&criticalInterrupt);
	manager.update();
	check(manager.isCurrentlyPlaying(criticalHandle)
		&& !manager.isCurrentlyPlaying(criticalInterruptHandle),
		"AC_INTERRUPT cannot steal INI-critical audio whose runtime priority was never overridden");
	manager.stopAudio(AudioAffect_Sound3D);
	manager.update();
	deleteInstance(interruptInfo);
	deleteInstance(criticalInfo);

	manager.setChannelLimitsForTest(1U, 2U, 1U);
	AudioEventInfo *protectedLoopInfo = newInstance(AudioEventInfo);
	*protectedLoopInfo = *lowInfo;
	protectedLoopInfo->m_priority = AP_LOWEST;
	protectedLoopInfo->m_control = AC_LOOP;
	protectedLoopInfo->m_loopCount = 10;
	for (int equalPriority = 0; equalPriority < 2; ++equalPriority) {
		FixtureEvent protectedLoop(AsciiString("policy-protected-loop"));
		protectedLoop.setAudioEventInfo(protectedLoopInfo);
		protectedLoop.setPosition(&voiceReplacementPosition);
		const AudioHandle protectedLoopHandle = manager.addAudioEvent(&protectedLoop);
		manager.update();
		AudioEventInfo *eligibleInfo = newInstance(AudioEventInfo);
		*eligibleInfo = *lowInfo;
		eligibleInfo->m_priority = equalPriority ? AP_LOWEST : AP_LOW;
		FixtureEvent eligibleEvent(AsciiString("policy-eligible-victim"));
		eligibleEvent.setAudioEventInfo(eligibleInfo);
		eligibleEvent.setPosition(&voiceReplacementPosition);
		const AudioHandle eligibleHandle = manager.addAudioEvent(&eligibleEvent);
		manager.update();
		FixtureEvent incomingEvent(AsciiString("policy-eligible-replacement"));
		incomingEvent.setAudioEventInfo(highInfo);
		incomingEvent.setPosition(&voiceReplacementPosition);
		check(manager.getNumAvailable3DSamples() == 0U
			&& manager.isPlayingLowerPriority(&incomingEvent),
			"full-pool admission finds an eligible victim beyond an older protected loop");
		const AudioHandle incomingHandle = manager.addAudioEvent(&incomingEvent);
		manager.update();
		check(manager.isCurrentlyPlaying(protectedLoopHandle)
			&& !manager.isCurrentlyPlaying(eligibleHandle)
			&& manager.isCurrentlyPlaying(incomingHandle) && manager.getActiveAudioCount() == 2U,
			equalPriority ? "equal-priority victim selection skips the older protected loop"
				: "lowest-priority protected loop does not conceal an eligible ordinary victim");
		manager.stopAudio(AudioAffect_Sound3D);
		manager.update();
		deleteInstance(eligibleInfo);
	}
	deleteInstance(protectedLoopInfo);

	manager.setChannelLimitsForTest(1U, 1U, 1U);
	Coord3D forcedPosition;
	forcedPosition.set(14.0f, 0.0f, 0.0f);
	FixtureEvent forcedFiller(AsciiString("policy-forced-filler"));
	forcedFiller.setAudioEventInfo(lowInfo);
	forcedFiller.setPosition(&forcedPosition);
	const AudioHandle forcedFillerHandle = manager.addAudioEvent(&forcedFiller);
	manager.update();
	check(manager.isCurrentlyPlaying(forcedFillerHandle),
		"forced-admission fixture fills the configured 3D channel pool");
	AudioEventInfo *forcedInfo = newInstance(AudioEventInfo);
	*forcedInfo = *lowInfo;
	forcedInfo->m_audioName = AsciiString("policy-forced-voice");
	forcedInfo->m_type = ST_WORLD | ST_VOICE;
	FixtureEvent forcedEvent(AsciiString("policy-forced-voice"));
	forcedEvent.setAudioEventInfo(forcedInfo);
	forcedEvent.setObjectID(static_cast<ObjectID>(99U));
	manager.friend_forcePlayAudioEventRTS(&forcedEvent);
	manager.update();
	check(manager.isObjectPlayingVoice(99U),
		"force-play admits a protected voice while its normal channel is full");
	AudioEventInfo *forcedHighInfo = newInstance(AudioEventInfo);
	*forcedHighInfo = *lowInfo;
	forcedHighInfo->m_audioName = AsciiString("policy-after-force-high");
	forcedHighInfo->m_priority = AP_HIGH;
	FixtureEvent forcedHigh(AsciiString("policy-after-force-high"));
	forcedHigh.setAudioEventInfo(forcedHighInfo);
	forcedHigh.setPosition(&forcedPosition);
	const AudioHandle forcedHighHandle = manager.addAudioEvent(&forcedHigh);
	manager.update();
	check(manager.isObjectPlayingVoice(99U) && manager.isCurrentlyPlaying(forcedHighHandle),
		"normal high-priority admission cannot evict a forced record");
	AudioEventInfo *forcedLowInfo = newInstance(AudioEventInfo);
	*forcedLowInfo = *lowInfo;
	forcedLowInfo->m_audioName = AsciiString("policy-after-force-low");
	FixtureEvent forcedLow(AsciiString("policy-after-force-low"));
	forcedLow.setAudioEventInfo(forcedLowInfo);
	forcedLow.setPosition(&forcedPosition);
	const AudioHandle forcedLowHandle = manager.addAudioEvent(&forcedLow);
	manager.update();
	check(manager.isObjectPlayingVoice(99U) && !manager.isCurrentlyPlaying(forcedLowHandle),
		"normal lower-priority admission leaves the forced record protected");
	manager.stopAudio(AudioAffect_Sound3D);
	manager.update();
	check(!manager.isObjectPlayingVoice(99U) && manager.getActiveAudioCount() == 0,
		"affect stop cleans up forced and normal records together");
	deleteInstance(forcedInfo);
	deleteInstance(forcedHighInfo);
	deleteInstance(forcedLowInfo);

	AudioSettings lifecycleSettings;
	lifecycleSettings.m_use3DSoundRangeVolumeFade = TRUE;
	lifecycleSettings.m_3DSoundRangeVolumeFadeExponent = 1.0f;
	lifecycleSettings.m_globalMinRange = 10;
	lifecycleSettings.m_globalMaxRange = 100;
	lifecycleSettings.m_minVolume = 0.01f;
	manager.setAudioSettingsForTest(&lifecycleSettings);
	AudioEventInfo *lifecycleInfo = newInstance(AudioEventInfo);
	*lifecycleInfo = *lowInfo;
	lifecycleInfo->m_control = AC_LOOP;
	lifecycleInfo->m_loopCount = 10;
	check(engine->activeVoiceCount == 0, "lifecycle fixtures start with no stale backend voices");
	for (int cycle = 0; cycle < 6; ++cycle) {
		for (int retirement = 0; retirement < 3; ++retirement) {
			g_nativeAudioDeadObjectForTest = FALSE;
			g_nativeAudioObjectPositionForTest.set(10.0f, 0.0f, 0.0f);
			FixtureEvent movingLoop(AsciiString("lifecycle-moving-loop"));
			movingLoop.setAudioEventInfo(lifecycleInfo);
			movingLoop.setObjectID(static_cast<ObjectID>(77U));
			const AudioHandle movingHandle = manager.addAudioEvent(&movingLoop);
			manager.update();
			check(manager.isCurrentlyPlaying(movingHandle)
				&& manager.getActiveAudioCount() == 1U && engine->activeVoiceCount == 1,
				"repeated positional lifecycle starts exactly one manager record and backend voice");
			if (cycle == 0 && retirement == 0) {
				check(engine->lastVoice != nullptr
					&& std::abs(engine->lastVoice->lastVolume - 0.00000838953f) < 0.00000001f,
					"zero minimum range uses the legacy provider epsilon after gain conversion");
				check(manager.isCurrentlyPlaying(movingHandle),
					"culling compares raw effective volume, not the quieter converted provider gain");
			}
			if (retirement == 0) {
				g_nativeAudioObjectPositionForTest.set(100.0f, 0.0f, 0.0f);
			} else if (retirement == 1) {
				g_nativeAudioDeadObjectForTest = TRUE;
			} else {
				manager.stopAudio(AudioAffect_Sound3D);
			}
			manager.update();
			check(!manager.isCurrentlyPlaying(movingHandle)
				&& manager.getActiveAudioCount() == 0U
				&& manager.getPendingAudioRequestCount() == 0U
				&& manager.getNumAvailable3DSamples() == 1U && engine->activeVoiceCount == 0,
				"repeated movement, death, and stop release records, requests, channels, and backend voices");
		}
	}
	g_nativeAudioDeadObjectForTest = FALSE;
	g_nativeAudioObjectPositionForTest.set(10.0f, 0.0f, 0.0f);
	FixtureEvent inaudibleLoop(AsciiString("lifecycle-inaudible-loop"));
	inaudibleLoop.setAudioEventInfo(lifecycleInfo);
	inaudibleLoop.setObjectID(static_cast<ObjectID>(77U));
	const AudioHandle inaudibleHandle = manager.addAudioEvent(&inaudibleLoop);
	manager.update();
	check(manager.isCurrentlyPlaying(inaudibleHandle), "range-volume fixture starts audibly");
	g_nativeAudioObjectPositionForTest.set(99.5f, 0.0f, 0.0f);
	manager.update();
	check(!manager.isCurrentlyPlaying(inaudibleHandle) && engine->activeVoiceCount == 0,
		"ordinary 3D loops retire below the minimum volume before reaching maximum range");
	{
		std::unique_ptr<FakeEngine> churnOwnedEngine = std::make_unique<FakeEngine>();
		FakeEngine *churnEngine = churnOwnedEngine.get();
		XAudio2AudioService churnService(std::move(churnOwnedEngine));
		StreamingAudioAssetSource churnSource(48000U);
		XAudio2AudioManager churnManager(&churnService, &churnSource);
		AudioSettings churnSettings;
		churnSettings.m_use3DSoundRangeVolumeFade = TRUE;
		churnSettings.m_3DSoundRangeVolumeFadeExponent = 1.0f;
		churnSettings.m_minVolume = 0.01f;
		churnManager.setAudioSettingsForTest(&churnSettings);
		churnManager.openDevice();
		AudioEventInfo *churnInfo = newInstance(AudioEventInfo);
		*churnInfo = *lifecycleInfo;
		churnInfo->m_audioName = AsciiString("permanent-ambient-retry");
		churnInfo->m_loopCount = 0;
		g_nativeAudioObjectPositionForTest.set(99.5f, 0.0f, 0.0f);
		for (int retry = 0; retry < 12; ++retry) {
			FixtureEvent ambient(AsciiString("permanent-ambient-retry"));
			ambient.setAudioEventInfo(churnInfo);
			ambient.setObjectID(static_cast<ObjectID>(77U));
			const AudioHandle handle = churnManager.addAudioEvent(&ambient);
			churnManager.update();
			check(handle != AHSV_Error && handle != AHSV_NotForLocal
				&& !churnManager.isCurrentlyPlaying(handle)
				&& churnManager.getPendingAudioRequestCount() == 0U
				&& churnManager.getActiveAudioCount() == 0U
				&& churnEngine->activeVoiceCount == 0
				&& churnEngine->voices.empty() && churnSource.openStreamCalls == 0,
				"inaudible permanent 3D ambient retries retain no record and open no PCM or voice");
		}
		g_nativeAudioObjectPositionForTest.set(10.0f, 0.0f, 0.0f);
		FixtureEvent audibleAmbient(AsciiString("permanent-ambient-retry"));
		audibleAmbient.setAudioEventInfo(churnInfo);
		audibleAmbient.setObjectID(static_cast<ObjectID>(77U));
		const AudioHandle audibleHandle = churnManager.addAudioEvent(&audibleAmbient);
		churnManager.update();
		check(churnManager.isCurrentlyPlaying(audibleHandle)
			&& churnManager.getActiveAudioCount() == 1U
			&& churnEngine->activeVoiceCount == 1
			&& churnEngine->voices.size() == 1U
			&& churnSource.openStreamCalls == 1
			&& churnEngine->lastVoice != nullptr && churnEngine->lastVoice->startCalls == 1,
			"the same permanent ambient is admitted and started once when it becomes audible");
		g_nativeAudioObjectPositionForTest.set(99.5f, 0.0f, 0.0f);
		churnManager.update();
		check(!churnManager.isCurrentlyPlaying(audibleHandle)
			&& churnEngine->activeVoiceCount == 0,
			"the audible ambient still retires when its owner moves below the volume threshold");
		churnManager.setChannelLimitsForTest(1U, 1U, 1U);
		AudioEventInfo *orderedLowInfo = newInstance(AudioEventInfo);
		*orderedLowInfo = *lowInfo;
		AudioEventInfo *orderedHighInfo = newInstance(AudioEventInfo);
		*orderedHighInfo = *orderedLowInfo;
		orderedHighInfo->m_priority = AP_HIGH;
		AudioEventInfo *orderedMediumInfo = newInstance(AudioEventInfo);
		*orderedMediumInfo = *orderedLowInfo;
		orderedMediumInfo->m_priority = AP_NORMAL;
		Coord3D nearPosition;
		nearPosition.set(10.0f, 0.0f, 0.0f);
		Coord3D quietPosition;
		quietPosition.set(99.5f, 0.0f, 0.0f);
		FixtureEvent orderedLow(AsciiString("ordered-low"));
		orderedLow.setAudioEventInfo(orderedLowInfo);
		orderedLow.setPosition(&nearPosition);
		const AudioHandle orderedLowHandle = churnManager.addAudioEvent(&orderedLow);
		churnManager.update();
		check(churnManager.isCurrentlyPlaying(orderedLowHandle)
			&& churnManager.getNumAvailable3DSamples() == 0U,
			"one-voice ordered fixture begins with an audible low-priority owner");
		const int opensBeforeOrderedRequests = churnSource.openStreamCalls;
		const std::size_t voicesBeforeOrderedRequests = churnEngine->voices.size();
		FixtureEvent orderedHigh(AsciiString("ordered-high-inaudible"));
		orderedHigh.setAudioEventInfo(orderedHighInfo);
		orderedHigh.setPosition(&quietPosition);
		const AudioHandle orderedHighHandle = churnManager.addAudioEvent(&orderedHigh);
		FixtureEvent orderedMedium(AsciiString("ordered-medium-audible"));
		orderedMedium.setAudioEventInfo(orderedMediumInfo);
		orderedMedium.setPosition(&nearPosition);
		const AudioHandle orderedMediumHandle = churnManager.addAudioEvent(&orderedMedium);
		check(orderedHighHandle != AHSV_NoSound && orderedMediumHandle != AHSV_NoSound
			&& churnManager.getPendingAudioRequestCount() == 2U,
			"both replacement candidates retain their FIFO request reservations");
		churnManager.update();
		check(!churnManager.isCurrentlyPlaying(orderedLowHandle)
			&& !churnManager.isCurrentlyPlaying(orderedHighHandle)
			&& !churnManager.isCurrentlyPlaying(orderedMediumHandle)
			&& churnManager.getActiveAudioCount() == 0U
			&& churnEngine->activeVoiceCount == 0
			&& churnSource.openStreamCalls == opensBeforeOrderedRequests
			&& churnEngine->voices.size() == voicesBeforeOrderedRequests,
			"inaudible high priority reserves the channel until retirement and blocks later medium audio");
		churnManager.closeDevice();
		deleteInstance(orderedLowInfo);
		deleteInstance(orderedHighInfo);
		deleteInstance(orderedMediumInfo);
		deleteInstance(churnInfo);
	}

	g_nativeAudioObjectPositionForTest.set(10.0f, 0.0f, 0.0f);
	FixtureEvent nullPositionLoop(AsciiString("lifecycle-null-position"));
	nullPositionLoop.setAudioEventInfo(lifecycleInfo);
	nullPositionLoop.setObjectID(static_cast<ObjectID>(77U));
	const AudioHandle nullPositionHandle = manager.addAudioEvent(&nullPositionLoop);
	manager.update();
	check(manager.isCurrentlyPlaying(nullPositionHandle), "null-position fixture starts with a live emitter");
	g_nativeAudioNullPositionForTest = TRUE;
	manager.update();
	g_nativeAudioNullPositionForTest = FALSE;
	check(!manager.isCurrentlyPlaying(nullPositionHandle) && engine->activeVoiceCount == 0,
		"a missing current emitter position retires its backend voice");

	for (int critical = 0; critical < 2; ++critical) {
		AudioEventInfo *exemptInfo = newInstance(AudioEventInfo);
		*exemptInfo = *lifecycleInfo;
		exemptInfo->m_type = critical ? ST_WORLD : ST_WORLD | ST_GLOBAL;
		exemptInfo->m_priority = critical ? AP_CRITICAL : AP_LOW;
		g_nativeAudioDeadObjectForTest = FALSE;
		g_nativeAudioObjectPositionForTest.set(10.0f, 0.0f, 0.0f);
		FixtureEvent exemptLoop(AsciiString("lifecycle-exempt-loop"));
		exemptLoop.setAudioEventInfo(exemptInfo);
		exemptLoop.setObjectID(static_cast<ObjectID>(77U));
		const AudioHandle exemptHandle = manager.addAudioEvent(&exemptLoop);
		manager.update();
		check(manager.isCurrentlyPlaying(exemptHandle), "range-exempt loop starts with a live emitter");
		if (!critical) {
			FakeVoice *ambientVoice = engine->lastVoice;
			manager.setVolume(0.5f, AudioAffect_Sound3D);
			manager.setVolume(0.25f,
				static_cast<AudioAffect>(AudioAffect_Sound3D | AudioAffect_SystemSetting));
			manager.update();
			check(ambientVoice != nullptr && std::abs(ambientVoice->lastVolume - 0.03125f) < 0.000001f,
				"3D ambiance converts combined live system-slider and script volume to legacy gain");
			manager.setVolume(0.0f,
				static_cast<AudioAffect>(AudioAffect_Sound3D | AudioAffect_SystemSetting));
			manager.update();
			check(manager.isCurrentlyPlaying(exemptHandle) && ambientVoice->lastVolume == 0.0f,
				"muting the 3D slider silences active global ambiance without retiring its loop");
			manager.setVolume(1.0f,
				static_cast<AudioAffect>(AudioAffect_Sound3D | AudioAffect_SystemSetting));
			manager.setVolume(1.0f, AudioAffect_Sound3D);
			manager.update();
			check(std::abs(ambientVoice->lastVolume - 1.0f) < 0.001f,
				"restoring the 3D slider restores the same active ambiance voice");
		}
		g_nativeAudioObjectPositionForTest.set(200.0f, 0.0f, 0.0f);
		manager.update();
		check(manager.isCurrentlyPlaying(exemptHandle)
			&& manager.getActiveAudioCount() == 1U && engine->activeVoiceCount == 1,
			critical ? "live INI-critical 3D loops survive range and volume culling"
				: "live global 3D loops survive range and volume culling");
		g_nativeAudioDeadObjectForTest = TRUE;
		manager.update();
		check(!manager.isCurrentlyPlaying(exemptHandle)
			&& manager.getActiveAudioCount() == 0U && engine->activeVoiceCount == 0,
			critical ? "critical priority never exempts a dead emitter from retirement"
				: "global audio never exempts a dead emitter from retirement");
		deleteInstance(exemptInfo);
	}
	g_nativeAudioDeadObjectForTest = FALSE;
	g_nativeAudioObjectPositionForTest.zero();
	AudioEventInfo *nonWorldInfo = newInstance(AudioEventInfo);
	*nonWorldInfo = *lifecycleInfo;
	nonWorldInfo->m_type = ST_UI;
	FixtureEvent nonWorldEvent(AsciiString("lifecycle-non-world-ui"));
	nonWorldEvent.setAudioEventInfo(nonWorldInfo);
	nonWorldEvent.setPosition(&outOfRangePosition);
	check(!nonWorldEvent.isPositionalAudio() && nonWorldEvent.getObjectID() == INVALID_ID,
		"position storage alone does not classify non-world UI audio as 3D or object-owned");
	const AudioHandle nonWorldHandle = manager.addAudioEvent(&nonWorldEvent);
	manager.update();
	g_nativeAudioNullPositionForTest = TRUE;
	manager.update();
	g_nativeAudioNullPositionForTest = FALSE;
	check(manager.isCurrentlyPlaying(nonWorldHandle),
		"3D emitter lifecycle checks do not retire non-world UI audio");
	manager.killAudioEventImmediately(nonWorldHandle);
	deleteInstance(nonWorldInfo);
	manager.setAudioSettingsForTest(nullptr);
	deleteInstance(lifecycleInfo);

	AudioEventInfo *pendingLimitInfo = newInstance(AudioEventInfo);
	*pendingLimitInfo = *lowInfo;
	pendingLimitInfo->m_limit = 1;
	pendingLimitInfo->m_sounds.clear();
	pendingLimitInfo->m_sounds.push_back(AsciiString("main.wav"));
	FixtureEvent pendingLimitedFirst(AsciiString("pending-limited"));
	pendingLimitedFirst.setAudioEventInfo(pendingLimitInfo);
	pendingLimitedFirst.setDelayForTest(100.0f);
	const AudioHandle pendingLimitedHandle = manager.addAudioEvent(&pendingLimitedFirst);
	FixtureEvent pendingLimitedSecond(AsciiString("pending-limited"));
	pendingLimitedSecond.setAudioEventInfo(pendingLimitInfo);
	check(pendingLimitedHandle != AHSV_NoSound
		&& manager.addAudioEvent(&pendingLimitedSecond) == AHSV_NoSound
		&& manager.getPendingAudioRequestCount() == 1,
		"pending requests count toward the per-event admission limit");
	manager.killAudioEventImmediately(pendingLimitedHandle);
	deleteInstance(pendingLimitInfo);

	catalog.setDurationMS(AsciiString("short.wav"), 1.0f);
	AudioEventInfo *nonLoopInfo = newInstance(AudioEventInfo);
	*nonLoopInfo = *lowInfo;
	nonLoopInfo->m_sounds.clear();
	nonLoopInfo->m_sounds.push_back(AsciiString("short.wav"));
	nonLoopInfo->m_loopCount = 2;
	nonLoopInfo->m_control = 0;
	FixtureEvent nonLoopEvent(AsciiString("non-loop"));
	nonLoopEvent.setAudioEventInfo(nonLoopInfo);
	const AudioHandle nonLoopHandle = manager.addAudioEvent(&nonLoopEvent);
	manager.update();
	manager.update();
	FakeVoice *nonLoopVoice = engine->lastVoice;
	check(nonLoopVoice != nullptr && nonLoopVoice->completeLastBuffer(),
		"fake backend completes non-loop audio");
	manager.update();
	manager.update();
	check(!manager.isCurrentlyPlaying(nonLoopHandle),
		"non-loop audio does not restart when only a loop count is present");

	AudioEventInfo *loopInfo = newInstance(AudioEventInfo);
	*loopInfo = *nonLoopInfo;
	loopInfo->m_control = AC_LOOP;
	FixtureEvent loopEvent(AsciiString("loop"));
	loopEvent.setAudioEventInfo(loopInfo);
	const AudioHandle loopHandle = manager.addAudioEvent(&loopEvent);
	manager.update();
	FakeVoice *loopVoice = engine->lastVoice;
	check(loopVoice != nullptr && loopVoice->completeLastBuffer(),
		"fake backend completes loop audio");
	manager.update();
	check(manager.isCurrentlyPlaying(loopHandle) && loopVoice->submitCalls == 2,
		"AC_LOOP audio restarts in the update that observes terminal phase completion");
	manager.stopAudio(AudioAffect_Sound);
	manager.update();

	// A completed attack consumes one loop in Miles. Decay plays only once,
	// after the finite loop count expires; zero is the infinite sentinel.
	struct PhaseSequenceCase
	{
		Bool attack;
		Bool decay;
		Bool looping;
		Int count;
		const char *sequence;
	};
	const PhaseSequenceCase phaseCases[] = {
		{FALSE, TRUE, TRUE, 1, "SD"},
		{FALSE, TRUE, TRUE, 2, "SSD"},
		{FALSE, TRUE, TRUE, 3, "SSSD"},
		{FALSE, TRUE, TRUE, 0, "SSSS"},
		{TRUE, TRUE, TRUE, 1, "AD"},
		{TRUE, TRUE, TRUE, 2, "ASD"},
		{TRUE, TRUE, TRUE, 3, "ASSD"},
		{TRUE, TRUE, TRUE, 0, "ASSS"},
		{TRUE, TRUE, FALSE, 3, "ASD"},
		{FALSE, TRUE, FALSE, 3, "SD"},
		{FALSE, FALSE, TRUE, 1, "S"},
		{TRUE, FALSE, TRUE, 2, "AS"}
	};
	for (const PhaseSequenceCase &phaseCase : phaseCases) {
		AudioAssetCatalog phaseCatalog;
		phaseCatalog.setDurationMS(AsciiString("phase-attack.wav"), 1.0f);
		phaseCatalog.setDurationMS(AsciiString("phase-sound.wav"), 2.0f);
		phaseCatalog.setDurationMS(AsciiString("phase-decay.wav"), 3.0f);
		std::unique_ptr<FakeEngine> phaseOwnedEngine = std::make_unique<FakeEngine>();
		FakeEngine *phaseEngine = phaseOwnedEngine.get();
		XAudio2AudioService phaseService(std::move(phaseOwnedEngine));
		XAudio2AudioManager phaseManager(&phaseService, &phaseCatalog);
		phaseManager.openDevice();
		AudioEventInfo *phaseInfo = newInstance(AudioEventInfo);
		*phaseInfo = *fixtureInfo;
		phaseInfo->m_sounds.clear();
		phaseInfo->m_sounds.push_back(AsciiString("phase-sound.wav"));
		phaseInfo->m_attackSounds.clear();
		phaseInfo->m_decaySounds.clear();
		if (phaseCase.attack) phaseInfo->m_attackSounds.push_back(AsciiString("phase-attack.wav"));
		if (phaseCase.decay) phaseInfo->m_decaySounds.push_back(AsciiString("phase-decay.wav"));
		phaseInfo->m_control = phaseCase.looping ? AC_LOOP : 0;
		phaseInfo->m_loopCount = phaseCase.count;
		FixtureEvent phaseEvent(AsciiString("phase-sequence"));
		phaseEvent.setAudioEventInfo(phaseInfo);
		const AudioHandle phaseHandle = phaseManager.addAudioEvent(&phaseEvent);
		phaseManager.update();
		for (std::size_t portion = 0; phaseCase.sequence[portion] != '\0'; ++portion) {
			const char expected = phaseCase.sequence[portion];
			const std::size_t expectedBytes = (expected == 'A' ? 48U : expected == 'S' ? 96U : 144U) * 4U;
			const Bool active = phaseManager.isCurrentlyPlaying(phaseHandle);
			FakeVoice *phaseVoice = active ? phaseEngine->lastVoice : nullptr;
			check(phaseVoice != nullptr && phaseVoice->submitCalls == static_cast<int>(portion + 1)
				&& phaseVoice->submittedAudio.back().size() == expectedBytes,
				"every finite/infinite attack-body-decay portion matches the legacy sequence");
			check(phaseVoice != nullptr && phaseVoice->completeLastBuffer(),
				"phase sequence completion advances its real queued buffer");
			phaseManager.update();
		}
		if (phaseCase.looping && phaseCase.count == 0) {
			check(phaseManager.isCurrentlyPlaying(phaseHandle),
				"zero loop count remains active without entering decay");
			phaseManager.stopAudio(AudioAffect_Sound);
			phaseManager.update();
		}
		check(!phaseManager.isCurrentlyPlaying(phaseHandle),
			"finite phase sequence completes exactly, and infinite playback stops explicitly");
		phaseManager.closeDevice();
		deleteInstance(phaseInfo);
	}

	{
		std::unique_ptr<FakeEngine> budgetOwnedEngine = std::make_unique<FakeEngine>();
		FakeEngine *budgetEngine = budgetOwnedEngine.get();
		XAudio2AudioService budgetService(std::move(budgetOwnedEngine));
		XAudio2AudioManager budgetManager(&budgetService, &catalog);
		AudioSettings budgetSettings;
		budgetSettings.m_minVolume = 0.0f;
		budgetSettings.m_fadeAudioFrames = 3;
		budgetManager.setAudioSettingsForTest(&budgetSettings);
		budgetManager.setChannelLimitsForTest(1U, 1U, 3U);
		budgetManager.openDevice();
		AudioEventInfo *budgetMusicInfo = newInstance(AudioEventInfo);
		*budgetMusicInfo = *lowInfo;
		budgetMusicInfo->m_soundType = AT_Music;
		budgetMusicInfo->m_limit = 0;
		budgetMusicInfo->m_type = 0;
		budgetMusicInfo->m_sounds.clear();
		budgetMusicInfo->m_filename = AsciiString("long.wav");
		AudioEventInfo *budgetSpeechInfo = newInstance(AudioEventInfo);
		*budgetSpeechInfo = *budgetMusicInfo;
		budgetSpeechInfo->m_soundType = AT_Streaming;
		FixtureEvent oldTrack(AsciiString("budget-old-music"));
		oldTrack.setAudioEventInfo(budgetMusicInfo);
		const AudioHandle oldTrackHandle = budgetManager.addAudioEvent(&oldTrack);
		FixtureEvent dialogueOne(AsciiString("budget-dialogue-one"));
		dialogueOne.setAudioEventInfo(budgetSpeechInfo);
		const AudioHandle dialogueOneHandle = budgetManager.addAudioEvent(&dialogueOne);
		FixtureEvent dialogueTwo(AsciiString("budget-dialogue-two"));
		dialogueTwo.setAudioEventInfo(budgetSpeechInfo);
		const AudioHandle dialogueTwoHandle = budgetManager.addAudioEvent(&dialogueTwo);
		budgetManager.update();
		check(budgetManager.isCurrentlyPlaying(oldTrackHandle)
			&& budgetManager.isCurrentlyPlaying(dialogueOneHandle)
			&& budgetManager.isCurrentlyPlaying(dialogueTwoHandle),
			"old music and two dialogues are active before the victory transition");
		budgetManager.removeAudioEvent(AHSV_StopTheMusicFade);
		FixtureEvent victoryTrack(AsciiString("End_USA"));
		victoryTrack.setAudioEventInfo(budgetMusicInfo);
		const AudioHandle victoryHandle = budgetManager.addAudioEvent(&victoryTrack);
		FixtureEvent dialogueThree(AsciiString("budget-dialogue-three"));
		dialogueThree.setAudioEventInfo(budgetSpeechInfo);
		const AudioHandle dialogueThreeHandle = budgetManager.addAudioEvent(&dialogueThree);
		FixtureEvent dialogueFour(AsciiString("budget-dialogue-four"));
		dialogueFour.setAudioEventInfo(budgetSpeechInfo);
		check(victoryHandle >= AHSV_FirstHandle && dialogueThreeHandle >= AHSV_FirstHandle
			&& budgetManager.addAudioEvent(&dialogueFour) == AHSV_NoSound,
			"queued victory music has its own slot while pending dialogue obeys the three-stream cap");
		budgetManager.update();
		check(budgetManager.isCurrentlyPlaying(oldTrackHandle)
			&& budgetManager.isCurrentlyPlaying(victoryHandle)
			&& budgetManager.isCurrentlyPlaying(dialogueThreeHandle)
			&& budgetEngine->activeVoiceCount == 5,
			"fading old music and victory music coexist with three configured dialogue streams");
		AudioEventInfo *urgentMusicInfo = newInstance(AudioEventInfo);
		*urgentMusicInfo = *budgetMusicInfo;
		urgentMusicInfo->m_priority = AP_CRITICAL;
		urgentMusicInfo->m_control = AC_INTERRUPT;
		FixtureEvent urgentTrack(AsciiString("budget-urgent-music"));
		urgentTrack.setAudioEventInfo(urgentMusicInfo);
		for (int request = 0; request < 8; ++request) {
			check(budgetManager.addAudioEvent(&urgentTrack) == AHSV_NoSound,
				"full music budget rejects repeated higher-priority replacement promises");
		}
		budgetManager.friend_forcePlayAudioEventRTS(&urgentTrack);
		budgetManager.pauseAudio(AudioAffect_Music);
		check(budgetManager.addAudioEvent(&urgentTrack) == AHSV_NoSound
			&& budgetManager.getPendingAudioRequestCount() == 0,
			"paused and fading music count toward the same bound, including force-play requests");
		budgetManager.resumeAudio(AudioAffect_Music);
		budgetManager.update();
		budgetManager.update();
		budgetManager.update();
		check(!budgetManager.isCurrentlyPlaying(oldTrackHandle)
			&& budgetManager.isCurrentlyPlaying(victoryHandle)
			&& budgetManager.isCurrentlyPlaying(dialogueOneHandle)
			&& budgetManager.isCurrentlyPlaying(dialogueTwoHandle)
			&& budgetManager.isCurrentlyPlaying(dialogueThreeHandle)
			&& !budgetManager.hasMusicTrackCompleted(AsciiString("budget-old-music"), 1),
			"finishing the outgoing fade preserves victory and dialogue without false completion");
		budgetManager.stopAudio(AudioAffect_Music);
		budgetManager.update();
		oldTrack.setDelayForTest(100.0f);
		victoryTrack.setDelayForTest(100.0f);
		const AudioHandle pendingOldHandle = budgetManager.addAudioEvent(&oldTrack);
		const AudioHandle pendingVictoryHandle = budgetManager.addAudioEvent(&victoryTrack);
		budgetManager.pauseAudio(AudioAffect_Music);
		check(pendingOldHandle >= AHSV_FirstHandle && pendingVictoryHandle >= AHSV_FirstHandle
			&& budgetManager.addAudioEvent(&urgentTrack) == AHSV_NoSound
			&& budgetManager.getPendingAudioRequestCount() == 2,
			"two delayed paused music requests reserve both slots before any voice starts");
		budgetManager.stopAudio(AudioAffect_Music);
		check(!budgetManager.isCurrentlyPlaying(pendingOldHandle)
			&& !budgetManager.isCurrentlyPlaying(pendingVictoryHandle)
			&& budgetManager.isCurrentlyPlaying(dialogueOneHandle),
			"music stop clears pending reservations without stopping dialogue");
		oldTrack.setDelayForTest(0.0f);
		victoryTrack.setDelayForTest(0.0f);
		for (int fade = 0; fade < 2; ++fade) {
			budgetManager.stopAudio(AudioAffect_Music);
			budgetManager.update();
			const AudioHandle outgoingHandle = budgetManager.addAudioEvent(&oldTrack);
			budgetManager.update();
			budgetManager.removeAudioEvent(AHSV_StopTheMusicFade);
			FixtureEvent currentTrack(AsciiString("budget-current-music"));
			currentTrack.setAudioEventInfo(budgetMusicInfo);
			const AudioHandle currentHandle = budgetManager.addAudioEvent(&currentTrack);
			budgetManager.update();
			check(budgetManager.isCurrentlyPlaying(outgoingHandle)
				&& budgetManager.isCurrentlyPlaying(currentHandle),
				"a current track and outgoing fader fill both music slots before victory");
			budgetManager.removeAudioEvent(fade ? AHSV_StopTheMusicFade : AHSV_StopTheMusic);
			const AudioHandle orderedVictoryHandle = budgetManager.addAudioEvent(&victoryTrack);
			check(orderedVictoryHandle >= AHSV_FirstHandle,
				"a preceding queued music stop reserves room for the victory transition");
			budgetManager.update();
			check(budgetManager.isCurrentlyPlaying(orderedVictoryHandle)
				&& !budgetManager.isCurrentlyPlaying(outgoingHandle)
				&& budgetManager.isCurrentlyPlaying(currentHandle) == static_cast<Bool>(fade)
				&& budgetEngine->activeVoiceCount == 4 + fade,
				"victory replaces full music occupancy while preserving only the newest outgoing fade");
		}
		budgetManager.stopAudio(AudioAffect_Music);
		budgetManager.update();
		int acceptedMusicRequests = 0;
		for (int request = 0; request < 8; ++request) {
			budgetManager.removeAudioEvent(AHSV_StopTheMusic);
			if (budgetManager.addAudioEvent(&urgentTrack) >= AHSV_FirstHandle) {
				++acceptedMusicRequests;
			}
		}
		check(acceptedMusicRequests == 2,
			"ordered music stops cannot create more than two pending music reservations");
		budgetManager.update();
		check(budgetEngine->activeVoiceCount == 3,
			"a bounded music-stop burst preserves FIFO stops and unrelated dialogue");
		check(budgetEngine->peakVoiceCount <= 5,
			"music transitions never exceed two music voices alongside three dialogue voices");
		FixtureEvent fullBudgetVictorySpeech(AsciiString("full-budget-victory-speech"));
		fullBudgetVictorySpeech.setAudioEventInfo(budgetSpeechInfo);
		fullBudgetVictorySpeech.setUninterruptible(TRUE);
		budgetEngine->peakVoiceCount = budgetEngine->activeVoiceCount;
		const AudioHandle fullBudgetVictoryHandle = budgetManager.addAudioEvent(&fullBudgetVictorySpeech);
		check(fullBudgetVictoryHandle >= AHSV_FirstHandle,
			"uninterruptible victory speech is admitted when all three dialogue slots are occupied");
		budgetManager.update();
		check(budgetManager.isCurrentlyPlaying(fullBudgetVictoryHandle)
			&& !budgetManager.isCurrentlyPlaying(dialogueOneHandle)
			&& !budgetManager.isCurrentlyPlaying(dialogueTwoHandle)
			&& !budgetManager.isCurrentlyPlaying(dialogueThreeHandle)
			&& budgetEngine->activeVoiceCount == 1 && budgetEngine->peakVoiceCount <= 3,
			"full-budget victory takeover releases old dialogue before allocating its single voice");
		budgetManager.reset();
		check(budgetManager.getActiveAudioCount() == 0
			&& budgetManager.getPendingAudioRequestCount() == 0
			&& budgetManager.addAudioEvent(&urgentTrack) >= AHSV_FirstHandle,
			"reset clears both budgets and reopens music admission");
		budgetManager.closeDevice();
		deleteInstance(urgentMusicInfo);
		deleteInstance(budgetSpeechInfo);
		deleteInstance(budgetMusicInfo);
	}

	AudioEventInfo *musicOneInfo = newInstance(AudioEventInfo);
	*musicOneInfo = *lowInfo;
	musicOneInfo->m_audioName = AsciiString("music-one");
	musicOneInfo->m_soundType = AT_Music;
	musicOneInfo->m_sounds.clear();
	musicOneInfo->m_filename = AsciiString("short.wav");
	musicOneInfo->m_loopCount = 0;
	musicOneInfo->m_control = 0;
	AudioEventInfo *musicTwoInfo = newInstance(AudioEventInfo);
	*musicTwoInfo = *musicOneInfo;
	musicTwoInfo->m_audioName = AsciiString("music-two");
	manager.addAudioEventInfo(musicOneInfo);
	manager.addAudioEventInfo(musicTwoInfo);
	manager.setChannelLimitsForTest(1U, 1U, 2U);
	manager.addTrackName(AsciiString("music-one"));
	manager.addTrackName(AsciiString("music-two"));
	manager.setActiveMusicTrackForTest(AsciiString("music-one"));
	FixtureEvent musicEvent(AsciiString("music-one"));
	musicEvent.setAudioEventInfo(musicOneInfo);
	const AudioHandle musicHandle = manager.addAudioEvent(&musicEvent);
	manager.update();
	manager.update();
	FakeVoice *musicVoice = engine->lastVoice;
	check(manager.isCurrentlyPlaying(musicHandle) && manager.isMusicPlaying(),
		"music fixture starts through the native stream channel");
	manager.setVolume(0.25f,
		static_cast<AudioAffect>(AudioAffect_Music | AudioAffect_SystemSetting));
	manager.update();
	check(musicVoice != nullptr && std::abs(musicVoice->lastVolume - 0.08058564f) < 0.000001f,
		"active music streams apply legacy gain conversion to the live music slider");
	manager.setVolume(1.0f,
		static_cast<AudioAffect>(AudioAffect_Music | AudioAffect_SystemSetting));
	check(musicVoice != nullptr && musicVoice->completeLastBuffer(),
		"fake backend completes natural music playback");
	manager.update();
	manager.update();
	check(manager.isMusicPlaying() && manager.hasMusicTrackCompleted(AsciiString("music-one"), 1),
		"natural music EOS loops and records completion on the active track");
	const AsciiString nextTrack = manager.nextMusicTrack();
	check(nextTrack == AsciiString("music-two"),
		"next music selects and enqueues the next configured track");
	manager.update();
	check(manager.isMusicPlaying(), "next music transition leaves the new track active");
	const AsciiString previousTrack = manager.prevMusicTrack();
	check(previousTrack == AsciiString("music-one"),
		"previous music selects and enqueues the prior configured track");
	manager.update();
	check(manager.isMusicPlaying(), "previous music transition leaves the new track active");

	FixtureEvent forceEvent(AsciiString("music-two"));
	forceEvent.setAudioEventInfo(musicTwoInfo);
	manager.friend_forcePlayAudioEventRTS(&forceEvent);
	manager.update();
	check(manager.isMusicPlaying(), "force-play music enters the normal active lifecycle");
	manager.stopAudio(AudioAffect_Music);
	manager.update();
	check(!manager.isMusicPlaying() && !manager.hasMusicTrackCompleted(AsciiString("music-two"), 1),
		"stopped music does not record natural completion");

	{
		std::unique_ptr<FakeEngine> lifecycleMusicOwnedEngine = std::make_unique<FakeEngine>();
		FakeEngine *lifecycleMusicEngine = lifecycleMusicOwnedEngine.get();
		XAudio2AudioService lifecycleMusicService(std::move(lifecycleMusicOwnedEngine));
		XAudio2AudioManager lifecycleMusicManager(&lifecycleMusicService, &catalog);
		AudioSettings lifecycleMusicSettings;
		lifecycleMusicSettings.m_fadeAudioFrames = 3;
		lifecycleMusicSettings.m_minVolume = 0.0f;
		lifecycleMusicManager.setAudioSettingsForTest(&lifecycleMusicSettings);
		lifecycleMusicManager.openDevice();
		AudioEventInfo *lifecycleMusicInfo = newInstance(AudioEventInfo);
		*lifecycleMusicInfo = *lowInfo;
		lifecycleMusicInfo->m_audioName = AsciiString("native-music-loop");
		lifecycleMusicInfo->m_soundType = AT_Music;
		lifecycleMusicInfo->m_type = 0;
		lifecycleMusicInfo->m_sounds.clear();
		lifecycleMusicInfo->m_attackSounds.clear();
		lifecycleMusicInfo->m_decaySounds.clear();
		lifecycleMusicInfo->m_filename = AsciiString("short.wav");
		lifecycleMusicInfo->m_loopCount = 0;
		lifecycleMusicInfo->m_control = 0;
		FixtureEvent lifecycleMusic(AsciiString("native-music-loop"));
		lifecycleMusic.setAudioEventInfo(lifecycleMusicInfo);
		const AudioHandle lifecycleMusicHandle = lifecycleMusicManager.addAudioEvent(&lifecycleMusic);
		lifecycleMusicManager.update();
		lifecycleMusicManager.update();
		FakeVoice *lifecycleMusicVoice = lifecycleMusicEngine->lastVoice;
		const int firstMusicSubmitCalls = lifecycleMusicVoice == nullptr
			? 0 : lifecycleMusicVoice->submitCalls;
		check(lifecycleMusicHandle >= AHSV_FirstHandle
			&& lifecycleMusicManager.isCurrentlyPlaying(lifecycleMusicHandle)
			&& lifecycleMusicManager.isMusicPlaying()
			&& !lifecycleMusicManager.hasMusicTrackCompleted(AsciiString("native-music-loop"), 1),
			"music without AC_LOOP starts as one active track with zero completions");
		check(lifecycleMusicVoice != nullptr && lifecycleMusicVoice->completeLastBuffer(),
			"fake backend publishes the first repeated music EOS");
		lifecycleMusicManager.update();
		check(lifecycleMusicManager.isMusicPlaying()
			&& lifecycleMusicManager.hasMusicTrackCompleted(AsciiString("native-music-loop"), 1)
			&& lifecycleMusicVoice != nullptr
			&& lifecycleMusicVoice->submitCalls == firstMusicSubmitCalls + 1,
			"natural music EOS loops without AC_LOOP and records only the live playback");
		check(lifecycleMusicVoice != nullptr && lifecycleMusicVoice->completeLastBuffer(),
			"fake backend publishes the second repeated music EOS");
		lifecycleMusicManager.update();
		check(lifecycleMusicManager.isMusicPlaying()
			&& lifecycleMusicManager.hasMusicTrackCompleted(AsciiString("native-music-loop"), 2),
			"repeated natural music EOS increments the active playback completion count");
		lifecycleMusicManager.pauseAudio(AudioAffect_Music);
		check(!lifecycleMusicManager.isMusicPlaying()
			&& !lifecycleMusicManager.hasMusicTrackCompleted(AsciiString("native-music-loop"), 2),
			"paused music is excluded from active-track and completion queries");
		lifecycleMusicManager.resumeAudio(AudioAffect_Music);
		check(lifecycleMusicManager.isMusicPlaying()
			&& lifecycleMusicManager.hasMusicTrackCompleted(AsciiString("native-music-loop"), 2),
			"resuming music restores the same active playback completion count");
		lifecycleMusicManager.removeAudioEvent(AHSV_StopTheMusicFade);
		lifecycleMusicManager.update();
		check(!lifecycleMusicManager.isMusicPlaying()
			&& !lifecycleMusicManager.hasMusicTrackCompleted(AsciiString("native-music-loop"), 2),
			"fading music is excluded from active-track and completion queries");
		check(lifecycleMusicVoice != nullptr && lifecycleMusicVoice->completeLastBuffer(),
			"fake backend publishes completion for fading music");
		lifecycleMusicManager.update();
		lifecycleMusicManager.update();
		lifecycleMusicManager.update();
		check(lifecycleMusicManager.getActiveAudioCount() == 0
			&& !lifecycleMusicManager.isCurrentlyPlaying(lifecycleMusicHandle),
			"faded music reaches a terminal release without recording another completion");
		const AudioHandle sameNameMusicHandle = lifecycleMusicManager.addAudioEvent(&lifecycleMusic);
		lifecycleMusicManager.update();
		lifecycleMusicManager.update();
		FakeVoice *sameNameMusicVoice = lifecycleMusicEngine->lastVoice;
		check(sameNameMusicHandle >= AHSV_FirstHandle
			&& lifecycleMusicManager.isMusicPlaying()
			&& !lifecycleMusicManager.hasMusicTrackCompleted(AsciiString("native-music-loop"), 1),
			"a same-name music restart begins with a fresh completion count");
		check(sameNameMusicVoice != nullptr && sameNameMusicVoice->completeLastBuffer(),
			"fake backend publishes EOS for the same-name restart");
		lifecycleMusicManager.update();
		check(lifecycleMusicManager.hasMusicTrackCompleted(AsciiString("native-music-loop"), 1),
			"same-name music restart records its own first completion");
		lifecycleMusicManager.stopAudio(AudioAffect_Music);
		check(!lifecycleMusicManager.isMusicPlaying()
			&& !lifecycleMusicManager.hasMusicTrackCompleted(AsciiString("native-music-loop"), 1),
			"stopping music immediately removes it from active-track queries");
		lifecycleMusicManager.update();
		const AudioHandle resetMusicHandle = lifecycleMusicManager.addAudioEvent(&lifecycleMusic);
		lifecycleMusicManager.update();
		lifecycleMusicManager.update();
		FakeVoice *resetMusicVoice = lifecycleMusicEngine->lastVoice;
		check(resetMusicVoice != nullptr && resetMusicVoice->completeLastBuffer(),
			"fake backend publishes EOS before the music reset check");
		lifecycleMusicManager.update();
		check(lifecycleMusicManager.hasMusicTrackCompleted(AsciiString("native-music-loop"), 1),
			"music completion is observable before reset");
		lifecycleMusicManager.reset();
		check(lifecycleMusicManager.isOpen()
			&& lifecycleMusicManager.getActiveAudioCount() == 0
			&& !lifecycleMusicManager.isCurrentlyPlaying(resetMusicHandle)
			&& !lifecycleMusicManager.isMusicPlaying()
			&& !lifecycleMusicManager.hasMusicTrackCompleted(AsciiString("native-music-loop"), 1),
			"reset clears live music records and their completion history");
		const AudioHandle afterResetMusicHandle = lifecycleMusicManager.addAudioEvent(&lifecycleMusic);
		lifecycleMusicManager.update();
		lifecycleMusicManager.update();
		check(afterResetMusicHandle >= AHSV_FirstHandle
			&& lifecycleMusicManager.isMusicPlaying()
			&& !lifecycleMusicManager.hasMusicTrackCompleted(AsciiString("native-music-loop"), 1),
			"music after reset starts with zero completions");
		lifecycleMusicManager.stopAudio(AudioAffect_Music);
		lifecycleMusicManager.update();
		catalog.setDurationMS(AsciiString("native-zero-music.wav"), 0.0f);
		AudioEventInfo *emptyMusicInfo = newInstance(AudioEventInfo);
		*emptyMusicInfo = *lifecycleMusicInfo;
		emptyMusicInfo->m_audioName = AsciiString("native-empty-music");
		emptyMusicInfo->m_filename.clear();
		FixtureEvent emptyMusic(AsciiString("native-empty-music"));
		emptyMusic.setAudioEventInfo(emptyMusicInfo);
		const AudioHandle emptyMusicHandle = lifecycleMusicManager.addAudioEvent(&emptyMusic);
		lifecycleMusicManager.update();
		check(emptyMusicHandle >= AHSV_FirstHandle
			&& !lifecycleMusicManager.isCurrentlyPlaying(emptyMusicHandle)
			&& lifecycleMusicManager.getActiveAudioCount() == 0,
			"an all-empty music event fails terminally instead of spinning silently");
		AudioEventInfo *zeroMusicInfo = newInstance(AudioEventInfo);
		*zeroMusicInfo = *lifecycleMusicInfo;
		zeroMusicInfo->m_audioName = AsciiString("native-zero-music");
		zeroMusicInfo->m_filename = AsciiString("native-zero-music.wav");
		FixtureEvent zeroMusic(AsciiString("native-zero-music"));
		zeroMusic.setAudioEventInfo(zeroMusicInfo);
		const AudioHandle zeroMusicHandle = lifecycleMusicManager.addAudioEvent(&zeroMusic);
		lifecycleMusicManager.update();
		check(zeroMusicHandle >= AHSV_FirstHandle
			&& !lifecycleMusicManager.isCurrentlyPlaying(zeroMusicHandle)
			&& lifecycleMusicManager.getActiveAudioCount() == 0,
			"zero-duration music fails terminally instead of spinning silently");
		AudioEventInfo *missingMusicInfo = newInstance(AudioEventInfo);
		*missingMusicInfo = *lifecycleMusicInfo;
		missingMusicInfo->m_audioName = AsciiString("native-missing-music");
		missingMusicInfo->m_filename = AsciiString("native-missing-music.wav");
		FixtureEvent missingMusic(AsciiString("native-missing-music"));
		missingMusic.setAudioEventInfo(missingMusicInfo);
		const AudioHandle missingMusicHandle = lifecycleMusicManager.addAudioEvent(&missingMusic);
		lifecycleMusicManager.update();
		check(missingMusicHandle >= AHSV_FirstHandle
			&& !lifecycleMusicManager.isCurrentlyPlaying(missingMusicHandle)
			&& lifecycleMusicManager.getActiveAudioCount() == 0,
			"music decode failure fails terminally instead of spinning silently");
		lifecycleMusicManager.closeDevice();
		lifecycleMusicManager.setAudioSettingsForTest(nullptr);
		deleteInstance(emptyMusicInfo);
		deleteInstance(zeroMusicInfo);
		deleteInstance(missingMusicInfo);
		deleteInstance(lifecycleMusicInfo);
	}

	AudioSettings settings;
	settings.m_use3DSoundRangeVolumeFade = TRUE;
	settings.m_3DSoundRangeVolumeFadeExponent = 2.0f;
	settings.m_globalMinRange = 10;
	settings.m_globalMaxRange = 100;
	settings.m_fadeAudioFrames = 3;
	settings.m_minVolume = 0.0f;
	manager.setAudioSettingsForTest(&settings);
	manager.setVolume(0.5f, AudioAffect_Sound3D);
	AudioEventInfo *attenuationInfo = newInstance(AudioEventInfo);
	*attenuationInfo = *lowInfo;
	attenuationInfo->m_type = ST_WORLD | ST_GLOBAL;
	attenuationInfo->m_volume = 0.8f;
	attenuationInfo->m_volumeShift = 0.5f;
	attenuationInfo->m_minDistance = 0.0f;
	attenuationInfo->m_maxDistance = 100.0f;
	FixtureEvent attenuationEvent(AsciiString("configured-attenuation"));
	attenuationEvent.setAudioEventInfo(attenuationInfo);
	Coord3D attenuationPosition;
	attenuationPosition.set(55.0f, 0.0f, 0.0f);
	attenuationEvent.setPosition(&attenuationPosition);
	const AudioHandle attenuationHandle = manager.addAudioEvent(&attenuationEvent);
	manager.update();
	manager.update();
	FakeVoice *attenuationVoice = engine->lastVoice;
	check(attenuationVoice != nullptr
		&& std::abs(attenuationVoice->lastVolume - 0.007699386f) < 0.000001f,
		"3D output applies shifts, category and global range fade before legacy gain and provider falloff");
	check(attenuationVoice != nullptr && attenuationVoice->matrixCalls > 0
		&& attenuationVoice->matrixSourceChannels == 2
		&& attenuationVoice->matrixDestinationChannels == 2
		&& attenuationVoice->lastMatrix.size() == 4
		&& attenuationVoice->lastMatrix[2] + attenuationVoice->lastMatrix[3]
			> attenuationVoice->lastMatrix[0] + attenuationVoice->lastMatrix[1],
		"positional audio applies a right-biased stereo X3DAudio matrix");
	TheTacticalView = reinterpret_cast<View *>(static_cast<std::uintptr_t>(1));
	g_nativeAudioBaseUpdateCalls = 0;
	manager.update();
	TheTacticalView = nullptr;
	check(g_nativeAudioBaseUpdateCalls == 1
		&& std::abs(attenuationVoice->lastVolume - 0.002425155f) < 0.000001f,
		"active 3D output applies the base zoom adjustment exactly once before gain conversion");
	Coord3D listenerPosition;
	listenerPosition.set(55.0f, 0.0f, 0.0f);
	manager.setListenerPosition(&listenerPosition, nullptr);
	manager.update();
	check(std::abs(attenuationVoice->lastVolume - 0.06839904f) < 0.000001f,
		"coincident listener removes provider falloff while retaining legacy gain conversion");
	check(attenuationVoice->lastMatrix.size() == 4
		&& std::abs((attenuationVoice->lastMatrix[0] + attenuationVoice->lastMatrix[1])
			- (attenuationVoice->lastMatrix[2] + attenuationVoice->lastMatrix[3])) < 0.001f,
		"coincident listener and emitter produce a centered stereo matrix");
	Coord3D listenerBeyond;
	listenerBeyond.set(110.0f, 0.0f, 0.0f);
	manager.setListenerPosition(&listenerBeyond, nullptr);
	manager.update();
	check(attenuationVoice->lastMatrix.size() == 4
		&& attenuationVoice->lastMatrix[0] + attenuationVoice->lastMatrix[1]
			> attenuationVoice->lastMatrix[2] + attenuationVoice->lastMatrix[3],
		"mirrored listener position produces a left-biased stereo matrix");
	manager.setListenerPosition(&listenerPosition, nullptr);
	manager.update();
	manager.setAudioEventVolumeOverride(AsciiString("configured-attenuation"), 0.4f);
	check(std::abs(attenuationVoice->lastVolume - 0.02154435f) < 0.000001f,
		"active event volume override replaces event volume exactly once before gain conversion");
	manager.stopAudio(AudioAffect_Sound3D);
	manager.update();
	check(!manager.isCurrentlyPlaying(attenuationHandle), "3D attenuation fixture stops cleanly");
	FixtureEvent matrix2DEvent(AsciiString("matrix-2d"));
	matrix2DEvent.setAudioEventInfo(lowInfo);
	const AudioHandle matrix2DHandle = manager.addAudioEvent(&matrix2DEvent);
	manager.update();
	FakeVoice *matrix2DVoice = engine->lastVoice;
	check(manager.isCurrentlyPlaying(matrix2DHandle) && matrix2DVoice != nullptr
		&& matrix2DVoice->matrixCalls == 0,
		"non-positional audio does not receive an X3DAudio output matrix");
	manager.setVolume(0.25f,
		static_cast<AudioAffect>(AudioAffect_Sound | AudioAffect_SystemSetting));
	manager.update();
	check(matrix2DVoice != nullptr && std::abs(matrix2DVoice->lastVolume - 0.08058564f) < 0.000001f,
		"2D samples apply the legacy gain curve without provider distance attenuation");
	manager.setVolume(0.0f,
		static_cast<AudioAffect>(AudioAffect_Sound | AudioAffect_SystemSetting));
	manager.update();
	check(matrix2DVoice->lastVolume == 0.0f, "zero 2D slider volume produces exactly zero output gain");
	manager.setVolume(1.0f,
		static_cast<AudioAffect>(AudioAffect_Sound | AudioAffect_SystemSetting));
	manager.update();
	check(std::abs(matrix2DVoice->lastVolume - 0.81225239f) < 0.000001f,
		"unity 2D slider volume retains the legacy centered-pan output gain");
	manager.killAudioEventImmediately(matrix2DHandle);
	settings.m_use3DSoundRangeVolumeFade = FALSE;
	Coord3D origin;
	origin.zero();
	manager.setListenerPosition(&origin, &origin);
	manager.setAudioEventVolumeOverride(AsciiString("configured-attenuation"), -1.0f);
	const AudioHandle noFadeHandle = manager.addAudioEvent(&attenuationEvent);
	manager.update();
	FakeVoice *noFadeVoice = engine->lastVoice;
	check(noFadeVoice != nullptr
		&& std::abs(noFadeVoice->lastVolume - 0.01243619f) < 0.000001f,
		"disabled configured range fading still retains legacy provider distance attenuation");
	manager.killAudioEventImmediately(noFadeHandle);

	{
		StreamingAudioAssetSource fadeSource(120000U);
		std::unique_ptr<FakeEngine> chunkFadeOwnedEngine = std::make_unique<FakeEngine>();
		FakeEngine *chunkFadeEngine = chunkFadeOwnedEngine.get();
		XAudio2AudioService chunkFadeService(std::move(chunkFadeOwnedEngine));
		XAudio2AudioManager chunkFadeManager(&chunkFadeService, &fadeSource);
		AudioSettings chunkFadeSettings;
		chunkFadeSettings.m_minVolume = 0.0f;
		chunkFadeSettings.m_fadeAudioFrames = 12;
		chunkFadeManager.setAudioSettingsForTest(&chunkFadeSettings);
		chunkFadeManager.openDevice();
		AudioEventInfo *chunkFadeInfo = newInstance(AudioEventInfo);
		*chunkFadeInfo = *musicOneInfo;
		chunkFadeInfo->m_audioName = AsciiString("multichunk-fade");
		FixtureEvent chunkFadeEvent(AsciiString("multichunk-fade"));
		chunkFadeEvent.setAudioEventInfo(chunkFadeInfo);
		const AudioHandle chunkFadeHandle = chunkFadeManager.addAudioEvent(&chunkFadeEvent);
		chunkFadeManager.update();
		FakeVoice *chunkFadeVoice = chunkFadeEngine->lastVoice;
		check(chunkFadeVoice != nullptr && chunkFadeVoice->submitCalls == 2,
			"multichunk fade starts with two queued one-second buffers");
		chunkFadeManager.removeAudioEvent(AHSV_StopTheMusicFade);
		chunkFadeManager.update();
		const float firstFadeVolume = chunkFadeVoice == nullptr ? 0.0f : chunkFadeVoice->lastVolume;
		check(chunkFadeVoice != nullptr && chunkFadeVoice->completeOldestBuffer(),
			"outgoing music completes a non-terminal PCM chunk during its fade");
		chunkFadeManager.update();
		check(chunkFadeManager.isCurrentlyPlaying(chunkFadeHandle)
			&& chunkFadeEngine->activeVoiceCount == 1,
			"a non-terminal chunk completion must not retire fading music");
		if (chunkFadeManager.isCurrentlyPlaying(chunkFadeHandle)) {
			check(chunkFadeVoice->submitCalls == 3 && chunkFadeVoice->lastVolume > 0.0f
				&& chunkFadeVoice->lastVolume < firstFadeVolume,
				"fading music keeps replenishing PCM while its configured gain ramp continues");
			check(chunkFadeVoice->completeOldestBuffer(),
				"fading music completes its penultimate chunk after decoder EOF is known");
			chunkFadeManager.update();
			check(chunkFadeManager.isCurrentlyPlaying(chunkFadeHandle),
				"decoder EOF is not playback EOS while the final chunk remains queued");
			if (chunkFadeManager.isCurrentlyPlaying(chunkFadeHandle)) {
				check(chunkFadeVoice->completeOldestBuffer(),
					"fading music completes its final queued chunk");
				chunkFadeManager.update();
			}
		}
		check(!chunkFadeManager.isCurrentlyPlaying(chunkFadeHandle)
			&& chunkFadeEngine->activeVoiceCount == 0
			&& !chunkFadeManager.hasMusicTrackCompleted(AsciiString("multichunk-fade"), 1),
			"true EOS retires fading music without looping or recording a natural completion");
		const AudioHandle cancelledFadeHandle = chunkFadeManager.addAudioEvent(&chunkFadeEvent);
		chunkFadeManager.update();
		chunkFadeManager.removeAudioEvent(AHSV_StopTheMusicFade);
		chunkFadeManager.update();
		chunkFadeManager.stopAudio(AudioAffect_Music);
		chunkFadeManager.update();
		check(!chunkFadeManager.isCurrentlyPlaying(cancelledFadeHandle)
			&& chunkFadeEngine->activeVoiceCount == 0,
			"explicit cancellation still retires a multichunk fade immediately");
		const AudioHandle expiredFadeHandle = chunkFadeManager.addAudioEvent(&chunkFadeEvent);
		chunkFadeManager.update();
		chunkFadeManager.removeAudioEvent(AHSV_StopTheMusicFade);
		for (int frame = 0; frame != chunkFadeSettings.m_fadeAudioFrames + 1; ++frame) {
			chunkFadeManager.update();
		}
		check(!chunkFadeManager.isCurrentlyPlaying(expiredFadeHandle)
			&& chunkFadeEngine->activeVoiceCount == 0,
			"the configured fade deadline still stops music without requiring a PCM callback");
		chunkFadeManager.closeDevice();
		deleteInstance(chunkFadeInfo);
	}

	AudioEventInfo *fadeInfo = newInstance(AudioEventInfo);
	*fadeInfo = *musicOneInfo;
	fadeInfo->m_audioName = AsciiString("fade-music");
	FixtureEvent fadeEvent(AsciiString("fade-music"));
	fadeEvent.setAudioEventInfo(fadeInfo);
	const AudioHandle fadeHandle = manager.addAudioEvent(&fadeEvent);
	manager.update();
	FakeVoice *fadeVoice = engine->lastVoice;
	const float fadeStartVolume = fadeVoice == nullptr ? 0.0f : fadeVoice->lastVolume;
	manager.removeAudioEvent(AHSV_StopTheMusicFade);
	manager.update();
	check(fadeVoice != nullptr && fadeVoice->lastVolume > 0.0f
		&& fadeVoice->lastVolume < fadeStartVolume,
		"configured fade frame count reduces volume before stopping");
	check(fadeVoice != nullptr && fadeVoice->completeLastBuffer(),
		"fake backend completes a fade-pending music buffer");
	manager.update();
	check(!manager.isCurrentlyPlaying(fadeHandle)
		&& !manager.hasMusicTrackCompleted(AsciiString("fade-music"), 1),
		"completion observed during a pending fade is treated as an intentional stop");
	manager.update();
	manager.update();
	manager.update();
	check(!manager.isCurrentlyPlaying(fadeHandle)
		&& !manager.hasMusicTrackCompleted(AsciiString("fade-music"), 1),
		"faded music stops without recording natural completion");

	AudioEventInfo *speechInfo = newInstance(AudioEventInfo);
	*speechInfo = *lowInfo;
	speechInfo->m_soundType = AT_Streaming;
	speechInfo->m_sounds.clear();
	speechInfo->m_filename = AsciiString("short.wav");
	FixtureEvent guardedSpeech(AsciiString("guarded-speech"));
	guardedSpeech.setAudioEventInfo(speechInfo);
	guardedSpeech.setUninterruptible(TRUE);
	const AudioHandle guardedSpeechHandle = manager.addAudioEvent(&guardedSpeech);
	manager.update();
	check(manager.isCurrentlyPlaying(guardedSpeechHandle) && manager.getDisallowSpeech(),
		"uninterruptible native speech raises the disallow-speech guard");
	FixtureEvent blockedSpeech(AsciiString("blocked-speech"));
	blockedSpeech.setAudioEventInfo(speechInfo);
	const AudioHandle blockedSpeechHandle = manager.addAudioEvent(&blockedSpeech);
	check(blockedSpeechHandle == AHSV_NoSound || blockedSpeechHandle == AHSV_Error,
		"disallow-speech blocks a second native speech stream");
	manager.stopAudio(AudioAffect_Speech);
	manager.update();
	check(!manager.getDisallowSpeech(), "speech guard releases after native stream stop");
	const AudioHandle releasedSpeechHandle = manager.addAudioEvent(&blockedSpeech);
	manager.update();
	check(releasedSpeechHandle != AHSV_NoSound && manager.isCurrentlyPlaying(releasedSpeechHandle),
		"speech admission resumes after the uninterruptible stream ends");
	manager.stopAudio(AudioAffect_Speech);
	manager.update();

	FixtureEvent delayedSpeech(AsciiString("delayed-speech"));
	delayedSpeech.setAudioEventInfo(speechInfo);
	delayedSpeech.setDelayForTest(100.0f);
	const AudioHandle delayedSpeechHandle = manager.addAudioEvent(&delayedSpeech);
	FixtureEvent delayedTakeover(AsciiString("delayed-takeover"));
	delayedTakeover.setAudioEventInfo(speechInfo);
	delayedTakeover.setUninterruptible(TRUE);
	const AudioHandle delayedTakeoverHandle = manager.addAudioEvent(&delayedTakeover);
	manager.update();
	check(!manager.isCurrentlyPlaying(delayedSpeechHandle)
		&& manager.isCurrentlyPlaying(delayedTakeoverHandle),
		"uninterruptible speech removes already-pending speech before it can start");
	manager.killAudioEventImmediately(delayedTakeoverHandle);

	FixtureEvent regularSpeech(AsciiString("regular-speech"));
	regularSpeech.setAudioEventInfo(speechInfo);
	const AudioHandle regularSpeechHandle = manager.addAudioEvent(&regularSpeech);
	manager.update();
	check(manager.isCurrentlyPlaying(regularSpeechHandle),
		"a regular speech stream is active before uninterruptible takeover");
	FixtureEvent takeoverSpeech(AsciiString("takeover-speech"));
	takeoverSpeech.setAudioEventInfo(speechInfo);
	takeoverSpeech.setUninterruptible(TRUE);
	const AudioHandle takeoverSpeechHandle = manager.addAudioEvent(&takeoverSpeech);
	manager.update();
	check(!manager.isCurrentlyPlaying(regularSpeechHandle)
		&& manager.isCurrentlyPlaying(takeoverSpeechHandle)
		&& manager.getDisallowSpeech(),
		"starting uninterruptible speech synchronously stops existing speech");
	manager.killAudioEventImmediately(takeoverSpeechHandle);
	check(!manager.isCurrentlyPlaying(takeoverSpeechHandle)
		&& manager.getActiveAudioCount() == 0 && !manager.getDisallowSpeech(),
		"immediate speech kill synchronously releases the voice and guard");
	FixtureEvent firstScriptedSpeech(AsciiString("first-scripted-speech"));
	firstScriptedSpeech.setAudioEventInfo(speechInfo);
	firstScriptedSpeech.setUninterruptible(TRUE);
	FixtureEvent victorySpeech(AsciiString("victory-scripted-speech"));
	victorySpeech.setAudioEventInfo(speechInfo);
	victorySpeech.setUninterruptible(TRUE);
	const AudioHandle firstScriptedHandle = manager.addAudioEvent(&firstScriptedSpeech);
	const AudioHandle victorySpeechHandle = manager.addAudioEvent(&victorySpeech);
	check(firstScriptedHandle >= AHSV_FirstHandle && victorySpeechHandle >= AHSV_FirstHandle,
		"two same-tick uninterruptible scripted speech requests are admitted in order");
	manager.update();
	check(!manager.isCurrentlyPlaying(firstScriptedHandle)
		&& manager.isCurrentlyPlaying(victorySpeechHandle)
		&& manager.getActiveAudioCount() == 1 && manager.getDisallowSpeech(),
		"a later same-tick victory takeover survives and replaces earlier scripted speech");
	manager.killAudioEventImmediately(victorySpeechHandle);

	manager.setVolume(0.25f,
		static_cast<AudioAffect>(AudioAffect_Speech | AudioAffect_SystemSetting));
	FixtureEvent forcedSpeech(AsciiString("forced-speech"));
	forcedSpeech.setAudioEventInfo(speechInfo);
	manager.friend_forcePlayAudioEventRTS(&forcedSpeech);
	manager.update();
	check(engine->lastVoice != nullptr
		&& std::abs(engine->lastVoice->lastVolume - 0.08058564f) < 0.000001f,
		"briefing force-play converts the speech slider to legacy streaming gain");
	manager.setVolume(0.5f,
		static_cast<AudioAffect>(AudioAffect_Speech | AudioAffect_SystemSetting));
	manager.update();
	check(engine->lastVoice != nullptr
		&& std::abs(engine->lastVoice->lastVolume - 0.25584347f) < 0.000001f,
		"active speech streams update converted gain when the system slider changes");
	manager.stopAudio(AudioAffect_Speech);
	manager.update();
	manager.setVolume(1.0f,
		static_cast<AudioAffect>(AudioAffect_Speech | AudioAffect_SystemSetting));

	{
		FixtureEvent cancelledForcedSpeech(AsciiString("cancelled-forced-speech"));
		cancelledForcedSpeech.setAudioEventInfo(speechInfo);
		cancelledForcedSpeech.setDelayForTest(100.0f);
		for (int repeat = 0; repeat < 3; ++repeat) {
			manager.friend_forcePlayAudioEventRTS(&cancelledForcedSpeech);
			check(manager.getForcedAudioReservationCountForTest() == 1
				&& manager.getPendingAudioRequestCount() == 1,
				"forced delayed speech reserves exactly one pending handle");
			manager.stopAudio(AudioAffect_Speech);
			check(manager.getForcedAudioReservationCountForTest() == 0
				&& manager.getPendingAudioRequestCount() == 0,
				"cancelling delayed forced speech releases its reservation");
		}
		manager.friend_forcePlayAudioEventRTS(&cancelledForcedSpeech);
		check(manager.getForcedAudioReservationCountForTest() == 1
			&& manager.getPendingAudioRequestCount() == 1,
			"bulk-release fixture queues a delayed forced speech request");
		manager.closeDevice();
		check(manager.getForcedAudioReservationCountForTest() == 0
			&& manager.getPendingAudioRequestCount() == 0,
			"device close releases forced reservations with all pending requests");
		manager.openDevice();

		FixtureEvent delayedForcedSpeech(AsciiString("delayed-forced-speech"));
		delayedForcedSpeech.setAudioEventInfo(speechInfo);
		delayedForcedSpeech.setDelayForTest(100.0f);
		manager.friend_forcePlayAudioEventRTS(&delayedForcedSpeech);
		FixtureEvent forcedTakeoverSpeech(AsciiString("forced-takeover-speech"));
		forcedTakeoverSpeech.setAudioEventInfo(speechInfo);
		forcedTakeoverSpeech.setUninterruptible(TRUE);
		const AudioHandle takeoverSpeechHandle = manager.addAudioEvent(&forcedTakeoverSpeech);
		check(manager.getForcedAudioReservationCountForTest() == 1
			&& manager.getPendingAudioRequestCount() == 2,
			"speech takeover queues behind an older delayed forced request");
		manager.update();
		check(manager.isCurrentlyPlaying(takeoverSpeechHandle)
			&& manager.getActiveAudioCount() == 1
			&& manager.getPendingAudioRequestCount() == 0
			&& manager.getForcedAudioReservationCountForTest() == 0
			&& manager.getDisallowSpeech(),
			"speech takeover cancels delayed forced speech and releases the cancelled reservation");
		manager.stopAudio(AudioAffect_Speech);
		manager.update();

		AudioEventInfo *forcedVoiceInfo = newInstance(AudioEventInfo);
		*forcedVoiceInfo = *speechInfo;
		forcedVoiceInfo->m_audioName = AsciiString("forced-duplicate-voice");
		forcedVoiceInfo->m_type = ST_WORLD | ST_VOICE;
		FixtureEvent activeVoice(AsciiString("forced-duplicate-voice"));
		activeVoice.setAudioEventInfo(forcedVoiceInfo);
		activeVoice.setObjectID(static_cast<ObjectID>(400U));
		const AudioHandle activeVoiceHandle = manager.addAudioEvent(&activeVoice);
		manager.update();
		check(manager.isCurrentlyPlaying(activeVoiceHandle)
			&& manager.isObjectPlayingVoice(static_cast<UnsignedInt>(400U)),
			"duplicate-voice fixture starts its existing voice");
		FixtureEvent duplicateVoice(AsciiString("forced-duplicate-voice"));
		duplicateVoice.setAudioEventInfo(forcedVoiceInfo);
		duplicateVoice.setObjectID(static_cast<ObjectID>(400U));
		duplicateVoice.setUninterruptible(TRUE);
		manager.friend_forcePlayAudioEventRTS(&duplicateVoice);
		check(manager.getForcedAudioReservationCountForTest() == 1
			&& manager.getPendingAudioRequestCount() == 1,
			"forced duplicate voice queues one reservation before admission");
		manager.update();
		check(manager.isCurrentlyPlaying(activeVoiceHandle)
			&& manager.getActiveAudioCount() == 1
			&& manager.getPendingAudioRequestCount() == 0
			&& manager.getForcedAudioReservationCountForTest() == 0,
			"forced duplicate voice drops without evicting the active voice or leaking its reservation");
		manager.stopAudio(AudioAffect_Speech);
		manager.update();
		deleteInstance(forcedVoiceInfo);
	}

	std::unique_ptr<FakeEngine> replacementOwnedEngine = std::make_unique<FakeEngine>();
	FakeEngine *replacementEngine = replacementOwnedEngine.get();
	XAudio2AudioService replacementService(std::move(replacementOwnedEngine));
	XAudio2AudioManager replacementManager(&replacementService, &catalog);
	FileAudioAssetSource replacementSource(AsciiString(realRoot.string().c_str()));
	replacementManager.openDevice();
	AudioAssetCatalog replacementCatalog;
	replacementCatalog.setDurationMS(AsciiString("replacement.wav"), 100.0f);
	AudioEventInfo *replacementInfo = newInstance(AudioEventInfo);
	*replacementInfo = *lowInfo;
	replacementInfo->m_audioName = AsciiString("replacement-source");
	replacementInfo->m_sounds.clear();
	replacementInfo->m_sounds.push_back(AsciiString("main.wav"));
	FixtureEvent replacementEvent(AsciiString("replacement-source"));
	replacementEvent.setAudioEventInfo(replacementInfo);
	const AudioHandle replacementHandle = replacementManager.addAudioEvent(&replacementEvent);
	replacementManager.update();
	check(replacementEngine->lastVoice != nullptr
		&& replacementManager.isCurrentlyPlaying(replacementHandle)
		&& replacementManager.getActiveAudioCount() == 1,
		"source replacement fixture starts with an active native record");
	replacementManager.setAssetSource(&replacementCatalog);
	check(replacementManager.isOpen() && replacementManager.getActiveAudioCount() == 0
		&& !replacementManager.isCurrentlyPlaying(replacementHandle),
		"replacing the asset source quiesces active records before admission resumes");
	replacementInfo->m_audioName = AsciiString("replacement-file");
	replacementInfo->m_sounds.clear();
	replacementInfo->m_sounds.push_back(AsciiString("replacement.wav"));
	replacementManager.setAssetSource(&replacementSource);
	check(replacementSource.getVirtualFileSource() != nullptr,
		"replacement FileAudioAssetSource receives a manager-owned virtual/BIG provider");
	FixtureEvent replacementFileEvent(AsciiString("replacement-file"));
	replacementFileEvent.setAudioEventInfo(replacementInfo);
	const AudioHandle replacementFileHandle = replacementManager.addAudioEvent(&replacementFileEvent);
	replacementManager.update();
	check(replacementManager.getFileLengthMS(AsciiString("replacement.wav")) == 100.0f
		&& replacementEngine->lastVoice != nullptr
		&& replacementManager.isCurrentlyPlaying(replacementFileHandle),
		"replacement FileAudioAssetSource decodes the actual replacement.wav after provider wiring");
	replacementManager.closeDevice();
	deleteInstance(replacementInfo);

	std::unique_ptr<FakeEngine> failureOwnedEngine = std::make_unique<FakeEngine>();
	FakeEngine *failureEngine = failureOwnedEngine.get();
	XAudio2AudioService failureService(std::move(failureOwnedEngine));
	XAudio2AudioManager failureManager(&failureService, &catalog);
	failureManager.openDevice();
	AudioEventInfo *failureMusicInfo = newInstance(AudioEventInfo);
	*failureMusicInfo = *lowInfo;
	failureMusicInfo->m_audioName = AsciiString("failure-create-music");
	failureMusicInfo->m_soundType = AT_Music;
	failureMusicInfo->m_type = 0;
	failureMusicInfo->m_sounds.clear();
	failureMusicInfo->m_filename = AsciiString("short.wav");
	FixtureEvent failureMusic(AsciiString("failure-create-music"));
	failureMusic.setAudioEventInfo(failureMusicInfo);
	failureEngine->failCreateVoice = TRUE;
	const AudioHandle failureCreateHandle = failureManager.addAudioEvent(&failureMusic);
	failureManager.update();
	check(failureCreateHandle != AHSV_NoSound && !failureManager.isCurrentlyPlaying(failureCreateHandle)
		&& failureManager.getActiveAudioCount() == 0
		&& !failureManager.hasMusicTrackCompleted(AsciiString("failure-create-music"), 1),
		"voice-create failure releases the music handle without false natural completion");

	AudioEventInfo *failureResetInfo = newInstance(AudioEventInfo);
	*failureResetInfo = *speechInfo;
	failureResetInfo->m_audioName = AsciiString("failure-reset-speech");
	FixtureEvent failureReset(AsciiString("failure-reset-speech"));
	failureReset.setAudioEventInfo(failureResetInfo);
	failureReset.setUninterruptible(TRUE);
	failureEngine->failCreateVoice = FALSE;
	failureEngine->failStop = TRUE;
	const AudioHandle failureResetHandle = failureManager.addAudioEvent(&failureReset);
	failureManager.update();
	check(!failureManager.isCurrentlyPlaying(failureResetHandle)
		&& !failureManager.getDisallowSpeech(),
		"same-update voice-reset failure releases the native speech guard immediately");
	failureManager.update();
	check(!failureManager.isCurrentlyPlaying(failureResetHandle)
		&& failureManager.getActiveAudioCount() == 0 && !failureManager.getDisallowSpeech(),
		"voice-reset failure deterministically releases the speech guard and active handle");

	AudioEventInfo *failureSubmitInfo = newInstance(AudioEventInfo);
	*failureSubmitInfo = *lowInfo;
	failureSubmitInfo->m_audioName = AsciiString("failure-submit");
	failureSubmitInfo->m_sounds.clear();
	failureSubmitInfo->m_sounds.push_back(AsciiString("short.wav"));
	FixtureEvent failureSubmit(AsciiString("failure-submit"));
	failureSubmit.setAudioEventInfo(failureSubmitInfo);
	failureEngine->failStop = FALSE;
	failureEngine->failSubmit = TRUE;
	const AudioHandle failureSubmitHandle = failureManager.addAudioEvent(&failureSubmit);
	failureManager.update();
	check(!failureManager.isCurrentlyPlaying(failureSubmitHandle),
		"submit-failure fixture is terminal at the typed voice submission boundary");
	failureManager.update();
	check(!failureManager.isCurrentlyPlaying(failureSubmitHandle)
		&& failureManager.getActiveAudioCount() == 0,
		"voice-submit failure releases the active handle without waiting forever");
	failureManager.closeDevice();
	deleteInstance(failureMusicInfo);
	deleteInstance(failureResetInfo);
	deleteInstance(failureSubmitInfo);

	std::unique_ptr<FakeEngine> recoveryOwnedEngine = std::make_unique<FakeEngine>();
	FakeEngine *recoveryEngine = recoveryOwnedEngine.get();
	auto recoveryService = std::make_unique<XAudio2AudioService>(std::move(recoveryOwnedEngine));
	XAudio2AudioManager recoveryManager(nullptr, &catalog);
	recoveryManager.setOwnedServiceForTest(std::move(recoveryService));
	recoveryManager.openDevice();
	const UnsignedInt recoveryGeneration = recoveryManager.getLifecycleGeneration();
	check(recoveryManager.runInjectedPlaybackProbe(AsciiString("short.wav")),
		"owned recovery fixture submits before a critical failure");
	recoveryEngine->emitCritical(E_ABORT);
	recoveryManager.update();
	check(recoveryManager.isOpen()
		&& recoveryManager.getLifecycleGeneration() != recoveryGeneration
		&& recoveryEngine->stopCalls == 1 && recoveryEngine->closeCalls == 1
		&& recoveryEngine->openCalls == 2 && recoveryEngine->startCalls == 2,
		"owned manager quiesces and reopens its service after a critical failure");
	check(recoveryManager.runInjectedPlaybackProbe(AsciiString("short.wav")),
		"owned manager admits fresh playback after critical-error recovery");
	recoveryManager.closeDevice();

	std::unique_ptr<FakeEngine> injectedFailureEngine = std::make_unique<FakeEngine>();
	FakeEngine *injectedFailureEngineView = injectedFailureEngine.get();
	XAudio2AudioService injectedFailureService(std::move(injectedFailureEngine));
	XAudio2AudioManager injectedFailureManager(&injectedFailureService, &catalog);
	injectedFailureManager.openDevice();
	injectedFailureEngineView->emitCritical(E_ABORT);
	injectedFailureManager.update();
	check(!injectedFailureManager.isOpen()
		&& injectedFailureService.state() == XAudio2AudioServiceState::FAILED
		&& injectedFailureEngineView->stopCalls == 0 && injectedFailureEngineView->closeCalls == 0,
		"injected manager leaves failed-service teardown to its external owner");
	injectedFailureManager.openDevice();
	check(!injectedFailureManager.isOpen() && injectedFailureEngineView->openCalls == 1,
		"injected manager cannot reopen a failed externally owned service");
	injectedFailureService.shutdown();
	check(injectedFailureService.open(), "external owner reopens its injected service after shutdown");
	injectedFailureManager.openDevice();
	check(injectedFailureManager.isOpen(),
		"injected manager resumes only after the external owner completes recovery");
	injectedFailureManager.closeDevice();
	injectedFailureService.shutdown();

	deleteInstance(lowInfo);
	deleteInstance(highInfo);
	deleteInstance(protectedInfo);
	deleteInstance(objectInfo);
	deleteInstance(nonLoopInfo);
	deleteInstance(loopInfo);
	deleteInstance(attenuationInfo);
	deleteInstance(fadeInfo);
	deleteInstance(speechInfo);
	deleteInstance(fixtureInfo);

	const UnsignedInt firstGeneration = manager.getLifecycleGeneration();
	manager.reset();
	check(manager.isOpen(), "manager reset reopens its reusable service");
	check(manager.getLifecycleGeneration() != firstGeneration,
		"manager reset advances the lifecycle generation");
	check(manager.runInjectedPlaybackProbe(AsciiString("decay.wav")),
		"manager admits playback after reset");

	const XAudio2PcmVoiceHandle staleHandle = service.createVoice();
	check(staleHandle.isValid(), "service allocates a typed voice for stale-generation test");
	check(service.resetVoice(staleHandle, 41), "service activates the first test generation");
	AudioPcmChunk staleChunk;
	staleChunk.sampleRate = 48000;
	staleChunk.channels = 2;
	staleChunk.frameCount = 1;
	staleChunk.data.assign(4, 0);
	staleChunk.generation = 40;
	check(service.submit(staleHandle, std::move(staleChunk)) == AudioPcmSubmitResult::DROPPED,
		"stale generation is rejected by the typed voice service");
	service.destroyVoice(staleHandle);
	manager.closeDevice();
	check(!manager.isOpen(), "manager close removes playback admission");
	std::filesystem::remove_all(realRoot);
	return failures == 0 ? 0 : 1;
}
