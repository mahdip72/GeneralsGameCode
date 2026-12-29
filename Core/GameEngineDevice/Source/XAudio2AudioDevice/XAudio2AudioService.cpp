#include "XAudio2AudioDevice/XAudio2AudioService.h"
#include "XAudio2AudioDevice/XAudio2AudioServiceOwner.h"

#include "Lib/FrameTimingDiagnostics.h"
#include "XAudio2AudioDevice/XAudio2NativeAudioEngine.h"
#include "XAudio2AudioDevice/XAudio2PcmVoice.h"

#if defined(RTS_XAUDIO2_HAS_JOB_OWNERSHIP)
#include "Lib/PipelineExecutionPolicy.h"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <new>

namespace
{
std::atomic<XAudio2AudioExecutionMode> defaultExecutionMode { XAudio2AudioExecutionMode::SHARED_OWNER };
std::atomic<bool> defaultExecutionModeOverridden { false };

XAudio2AudioExecutionMode configuredExecutionMode() noexcept
{
	if (defaultExecutionModeOverridden.load(std::memory_order_acquire))
		return defaultExecutionMode.load(std::memory_order_acquire);
#if defined(RTS_XAUDIO2_HAS_JOB_OWNERSHIP)
	return rts::UseParallelPipelines() ? XAudio2AudioExecutionMode::SHARED_OWNER
		: XAudio2AudioExecutionMode::SERIAL_REFERENCE;
#else
	return XAudio2AudioExecutionMode::SHARED_OWNER;
#endif
}

X3DAUDIO_VECTOR makeVector(const float values[3]) noexcept
{
	return X3DAUDIO_VECTOR { values[0], values[1], values[2] };
}

bool isFinitePose(const XAudio2SpatializationPose &pose) noexcept
{
	for (float value : pose.position) if (!std::isfinite(value)) return false;
	for (float value : pose.front) if (!std::isfinite(value)) return false;
	for (float value : pose.top) if (!std::isfinite(value)) return false;
	return true;
}

void makeLegacyStereoPointMatrix(const XAudio2SpatializationPose &listener,
	const XAudio2SpatializationPose &emitter, float *matrix) noexcept
{
	// Miles Fast 2D uses the full 3D direction, an angle-linear stereo split,
	// and .75 rear gain. Keep its distance/volume law in the audio manager.
	double direction[3];
	double distanceSquared = 0.0;
	for (int component = 0; component < 3; ++component) {
		direction[component] = static_cast<double>(emitter.position[component])
			- listener.position[component];
		distanceSquared += direction[component] * direction[component];
	}
	const double distance = std::sqrt(distanceSquared);
	if (distance > 0.0) {
		for (double &component : direction) component /= distance;
	} else {
		// This is the provider's zero-direction fallback; near positions pan center.
		direction[0] = 1.0;
		direction[1] = direction[2] = 0.0;
	}
	double frontDot = 0.0;
	double rightDot = 0.0;
	for (int component = 0; component < 3; ++component) {
		const int next = (component + 1) % 3;
		const int last = (component + 2) % 3;
		const double right = static_cast<double>(listener.top[next]) * listener.front[last]
			- static_cast<double>(listener.top[last]) * listener.front[next];
		frontDot += direction[component] * listener.front[component];
		rightDot += direction[component] * right;
	}
	constexpr double pi = 3.14159265358979323846;
	const double pan = distance > 0.0001f
		? std::acos(std::clamp(rightDot, -1.0, 1.0)) / pi : 0.5;
	const double rearGain = frontDot < 0.0 ? 0.75 : 1.0;
	// Destination-major matrix; existing mono expansion normalization halves it.
	matrix[0] = matrix[1] = static_cast<float>(pan * rearGain);
	matrix[2] = matrix[3] = static_cast<float>((1.0 - pan) * rearGain);
}
}

XAudio2AudioService::XAudio2AudioService() :
	XAudio2AudioService(nullptr, configuredExecutionMode())
{
}

XAudio2AudioService::XAudio2AudioService(std::unique_ptr<IXAudio2AudioEngineBackend> backend) :
	XAudio2AudioService(std::move(backend), XAudio2AudioExecutionMode::SERIAL_REFERENCE)
{
}

XAudio2AudioService::XAudio2AudioService(std::unique_ptr<IXAudio2AudioEngineBackend> backend,
	XAudio2AudioExecutionMode executionMode) :
	m_backend(std::move(backend)),
	m_nextHandleGeneration(1),
	m_state(XAudio2AudioServiceState::CLOSED),
	m_lastError(S_OK)
{
	if (executionMode == XAudio2AudioExecutionMode::SHARED_OWNER) {
		m_executionOwner = std::make_unique<XAudio2AudioServiceOwner>(std::move(m_backend));
	} else if (m_backend == nullptr) {
		m_backend = std::make_unique<XAudio2NativeAudioEngine>();
	}
}

XAudio2AudioService::~XAudio2AudioService()
{
	shutdown();
}

void XAudio2AudioService::setDefaultExecutionMode(XAudio2AudioExecutionMode mode) noexcept
{
	defaultExecutionMode.store(mode, std::memory_order_release);
	defaultExecutionModeOverridden.store(true, std::memory_order_release);
}

XAudio2AudioOwnerMetrics XAudio2AudioService::ownerMetrics() const noexcept
{
	if (m_executionOwner) return m_executionOwner->metrics();
	XAudio2AudioOwnerMetrics metrics;
	metrics.forcedSerial = true;
	return metrics;
}

bool XAudio2AudioService::synchronize() noexcept
{
	if (m_executionOwner) return m_executionOwner->synchronize();
	serviceVoices();
	return isOpen();
}

HRESULT XAudio2AudioService::normalizeFailure(HRESULT error) noexcept
{
	return XAudio2FailurePublication::normalize(error);
}

XAudio2PcmVoiceHandle XAudio2AudioService::invalidHandle() const noexcept
{
	return XAudio2PcmVoiceHandle {};
}

bool XAudio2AudioService::open()
{
	if (m_executionOwner) return m_executionOwner->open();
	std::lock_guard<std::mutex> lock(m_mutex);
	const XAudio2AudioServiceState currentState = m_state.load(std::memory_order_acquire);
	if (currentState == XAudio2AudioServiceState::RUNNING) {
		if (m_failurePublication.hasFailure()) {
			processPendingFailureLocked();
		}
		return m_state.load(std::memory_order_acquire) == XAudio2AudioServiceState::RUNNING
			&& !m_failurePublication.hasFailure();
	}
	if (currentState != XAudio2AudioServiceState::CLOSED) {
		return false;
	}

	// A previous failed cycle is consumed only after its resources are closed.
	// Advance past any retained publication before opening a new generation.
	m_failurePublication.clear();
	m_failureHandled = false;
	m_spatializationReady = false;
	m_outputDetails = {};
	m_state.store(XAudio2AudioServiceState::OPENING, std::memory_order_release);
	m_lastError.store(S_OK, std::memory_order_release);

	auto unwind = [this](bool engineStarted, HRESULT fallback) noexcept {
		// Publish a fallback before changing state so a callback racing the owner
		// cannot publish a later error and make the result ambiguous.
		m_failurePublication.publish(fallback);
		m_state.store(XAudio2AudioServiceState::QUIESCING, std::memory_order_release);
		if (engineStarted) {
			const HRESULT stopResult = m_backend->stop();
			if (FAILED(stopResult)) {
				m_failurePublication.publish(stopResult);
			}
		}
		const HRESULT closeResult = m_backend->close();
		if (FAILED(closeResult)) {
			m_failurePublication.publish(closeResult);
		}
		const HRESULT firstFailure = m_failurePublication.failure();
		m_spatializationReady = false;
		m_outputDetails = {};
		m_failurePublication.clear();
		m_failureHandled = false;
		m_state.store(XAudio2AudioServiceState::CLOSED, std::memory_order_release);
		m_lastError.store(firstFailure, std::memory_order_release);
		return false;
	};

	HRESULT result = m_backend->open(&XAudio2AudioService::criticalErrorThunk, this);
	if (FAILED(result)) {
		// Backend failures and callback failures use the same first-writer latch.
		m_failurePublication.publish(result);
	}
	if (FAILED(result)
		|| m_state.load(std::memory_order_acquire) != XAudio2AudioServiceState::OPENING
		|| m_failurePublication.hasFailure()) {
		return unwind(false, normalizeFailure(result));
	}

	XAudio2OutputDetails outputDetails;
	result = m_backend->getOutputDetails(outputDetails);
	if (result == E_NOTIMPL) {
		result = S_OK;
	} else if (FAILED(result) || outputDetails.channelMask == 0
		|| outputDetails.channelCount == 0
		|| outputDetails.channelCount > XAUDIO2_MAX_AUDIO_CHANNELS) {
		return unwind(false, FAILED(result) ? result : E_INVALIDARG);
	} else {
		result = X3DAudioInitialize(outputDetails.channelMask,
			X3DAUDIO_SPEED_OF_SOUND, m_x3dHandle);
		if (FAILED(result)) {
			return unwind(false, result);
		}
		m_outputDetails = outputDetails;
		m_spatializationReady = true;
	}

	result = m_backend->start();
	if (FAILED(result)) {
		m_failurePublication.publish(result);
	}
	if (FAILED(result) || m_failurePublication.hasFailure()
		|| m_state.load(std::memory_order_acquire) != XAudio2AudioServiceState::OPENING) {
		// Start may have partially initialized the backend, so stop before close.
		return unwind(true, normalizeFailure(result));
	}

	const std::uint64_t beforeCommit = m_failurePublication.snapshot();
	std::uint64_t committedPublication = 0;
	if (!m_failurePublication.tryCommit(beforeCommit, committedPublication)) {
		return unwind(true, E_FAIL);
	}

	XAudio2AudioServiceState expectedState = XAudio2AudioServiceState::OPENING;
	if (!m_state.compare_exchange_strong(expectedState, XAudio2AudioServiceState::RUNNING,
			std::memory_order_acq_rel, std::memory_order_acquire)) {
		return unwind(true, E_FAIL);
	}

	// The final publication check is the success linearization point.  A
	// callback that began before this check either won tryCommit above or makes
	// this validation fail before open returns success.
	if (m_failurePublication.snapshot() != committedPublication
		|| m_failurePublication.hasFailure()
		|| m_state.load(std::memory_order_acquire) != XAudio2AudioServiceState::RUNNING) {
		return unwind(true, E_FAIL);
	}
	return true;
}

bool XAudio2AudioService::processPendingFailureLocked() noexcept
{
	if (!m_failurePublication.hasFailure() || m_failureHandled) {
		return false;
	}

	// Do not clear the latch while the service remains FAILED.  Keeping the
	// first publication prevents a later callback from replacing the error
	// before shutdown/reopen establishes a new lifecycle generation.
	const HRESULT error = m_failurePublication.failure();
	m_lastError.store(error, std::memory_order_release);
	const XAudio2AudioServiceState currentState = m_state.load(std::memory_order_acquire);
	if (currentState != XAudio2AudioServiceState::CLOSED
		&& currentState != XAudio2AudioServiceState::QUIESCING) {
		m_state.store(XAudio2AudioServiceState::FAILED, std::memory_order_release);
	}
	for (VoiceRecord &record : m_voices) {
		if (record.voice != nullptr) {
			record.voice->failFromService(error);
		}
	}
	m_failureHandled = true;
	return true;
}

bool XAudio2AudioService::processPendingFailure() noexcept
{
	if (m_executionOwner) return m_executionOwner->processPendingFailure();
	std::lock_guard<std::mutex> lock(m_mutex);
	return processPendingFailureLocked();
}

void XAudio2AudioService::shutdown()
{
	if (m_executionOwner) { m_executionOwner->shutdown(); return; }
	std::lock_guard<std::mutex> lock(m_mutex);
	const XAudio2AudioServiceState currentState = m_state.load(std::memory_order_acquire);
	if (currentState == XAudio2AudioServiceState::CLOSED) {
		m_failurePublication.clear();
		m_failureHandled = false;
		return;
	}
	if (currentState == XAudio2AudioServiceState::QUIESCING) {
		return;
	}

	processPendingFailureLocked();
	m_state.store(XAudio2AudioServiceState::QUIESCING, std::memory_order_release);

	HRESULT firstFailure = m_failurePublication.hasFailure()
		? m_failurePublication.failure()
		: m_lastError.load(std::memory_order_acquire);
	for (VoiceRecord &record : m_voices) {
		if (record.voice != nullptr) {
			record.voice->close();
			const HRESULT voiceFailure = record.voice->getLastError();
			if (SUCCEEDED(firstFailure) && FAILED(voiceFailure)) {
				firstFailure = voiceFailure;
			}
			record.voice.reset();
		}
		record.backend.reset();
		record.generation = 0;
	}
	m_voices.clear();

	const HRESULT stopResult = m_backend->stop();
	if (FAILED(stopResult)) {
		m_failurePublication.publish(stopResult);
		if (SUCCEEDED(firstFailure)) {
			firstFailure = stopResult;
		}
	}
	const HRESULT closeResult = m_backend->close();
	if (FAILED(closeResult)) {
		m_failurePublication.publish(closeResult);
		if (SUCCEEDED(firstFailure)) {
			firstFailure = closeResult;
		}
	}

	if (SUCCEEDED(firstFailure) && m_failurePublication.hasFailure()) {
		firstFailure = m_failurePublication.failure();
	}
	m_failurePublication.clear();
	m_failureHandled = false;
	m_spatializationReady = false;
	m_outputDetails = {};
	m_state.store(XAudio2AudioServiceState::CLOSED, std::memory_order_release);
	m_lastError.store(firstFailure, std::memory_order_release);
}

bool XAudio2AudioService::isOpen() const noexcept
{
	if (m_executionOwner) return m_executionOwner->state() == XAudio2AudioServiceState::RUNNING;
	return m_state.load(std::memory_order_acquire) == XAudio2AudioServiceState::RUNNING
		&& !m_failurePublication.hasFailure();
}

XAudio2AudioServiceState XAudio2AudioService::state() const noexcept
{
	if (m_executionOwner) return m_executionOwner->state();
	return m_state.load(std::memory_order_acquire);
}

HRESULT XAudio2AudioService::getLastError() const noexcept
{
	if (m_executionOwner) return m_executionOwner->getLastError();
	return m_lastError.load(std::memory_order_acquire);
}

bool XAudio2AudioService::isHandleOwnedLocked(XAudio2PcmVoiceHandle handle) const noexcept
{
	return handle.isValid() && handle.index < m_voices.size()
		&& m_voices[handle.index].generation == handle.generation
		&& m_voices[handle.index].voice != nullptr;
}

XAudio2PcmVoiceHandle XAudio2AudioService::createVoice(float maxFrequencyRatio) noexcept
{
	rts::frame_timing::Scope timing(rts::frame_timing::AudioVoiceCreate);
	if (m_executionOwner) return m_executionOwner->createVoice(maxFrequencyRatio);
	std::lock_guard<std::mutex> lock(m_mutex);
	processPendingFailureLocked();
	if (m_state.load(std::memory_order_acquire) != XAudio2AudioServiceState::RUNNING) {
		return invalidHandle();
	}
	const std::uint64_t beforeCommit = m_failurePublication.snapshot();

	std::unique_ptr<IXAudio2PcmVoiceBackend> backend;
	const HRESULT backendResult = m_backend->createPcmVoice(backend);
	if (FAILED(backendResult) || backend == nullptr) {
		if (backend != nullptr) {
			const HRESULT destroyResult = backend->destroyWithResult();
			if (SUCCEEDED(backendResult) && FAILED(destroyResult)) {
				m_lastError.store(destroyResult, std::memory_order_release);
			}
			backend.reset();
		}
		if (m_failurePublication.hasFailure()) {
			processPendingFailureLocked();
		} else {
			m_lastError.store(FAILED(backendResult) ? backendResult : normalizeFailure(backendResult),
				std::memory_order_release);
		}
		return invalidHandle();
	}

	std::unique_ptr<XAudio2PcmVoice> voice;
	try {
		voice = std::make_unique<XAudio2PcmVoice>(*backend);
	// Intentional catch-all: this block is only the voice allocation boundary.
	// Product GameMemory may throw legacy ERROR_OUT_OF_MEMORY instead of
	// std::bad_alloc; keep standalone targets independent of that allocator.
	} catch (...) {
		const HRESULT destroyResult = backend->destroyWithResult();
		if (m_failurePublication.hasFailure()) {
			processPendingFailureLocked();
		} else if (FAILED(destroyResult)) {
			m_lastError.store(destroyResult, std::memory_order_release);
		} else {
			m_lastError.store(E_OUTOFMEMORY, std::memory_order_release);
		}
		return invalidHandle();
	}

	if (!voice->open(maxFrequencyRatio)) {
		const HRESULT failure = normalizeFailure(voice->getLastError());
		// XAudio2PcmVoice deliberately does not own a partially-created backend
		// when create() fails; the service owns this defensive unwind.
		const HRESULT destroyResult = backend->destroyWithResult();
		backend.reset();
		if (m_failurePublication.hasFailure()) {
			processPendingFailureLocked();
		} else if (FAILED(failure)) {
			m_lastError.store(failure, std::memory_order_release);
		} else if (FAILED(destroyResult)) {
			m_lastError.store(destroyResult, std::memory_order_release);
		} else {
			m_lastError.store(failure, std::memory_order_release);
		}
		return invalidHandle();
	}

	std::size_t index = m_voices.size();
	for (std::size_t i = 0; i < m_voices.size(); ++i) {
		if (m_voices[i].voice == nullptr) {
			index = i;
			break;
		}
	}
	try {
		if (index == m_voices.size()) {
			m_voices.emplace_back();
		}
	// Intentional catch-all: this block only grows the voice-record storage.
	// Contain either standard or legacy product allocation failure before the
	// existing voice teardown and error publication run.
	} catch (...) {
		const HRESULT voiceFailure = voice->getLastError();
		voice->close();
		const HRESULT teardownFailure = voice->getLastError();
		backend.reset();
		if (m_failurePublication.hasFailure()) {
			processPendingFailureLocked();
		} else if (FAILED(voiceFailure)) {
			m_lastError.store(voiceFailure, std::memory_order_release);
		} else if (FAILED(teardownFailure)) {
			m_lastError.store(teardownFailure, std::memory_order_release);
		} else {
			m_lastError.store(E_OUTOFMEMORY, std::memory_order_release);
		}
		return invalidHandle();
	}

	std::uint64_t committedPublication = 0;
	const bool committed = m_state.load(std::memory_order_acquire)
		== XAudio2AudioServiceState::RUNNING
		&& !m_failurePublication.hasFailure()
		&& m_failurePublication.tryCommit(beforeCommit, committedPublication);
	if (!committed) {
		if (m_failurePublication.hasFailure()) {
			processPendingFailureLocked();
		} else {
			m_lastError.store(normalizeFailure(E_FAIL), std::memory_order_release);
		}
		voice->close();
		backend.reset();
		return invalidHandle();
	}
	if (m_state.load(std::memory_order_acquire) != XAudio2AudioServiceState::RUNNING
		|| m_failurePublication.hasFailure()
		|| m_failurePublication.snapshot() != committedPublication) {
		if (m_failurePublication.hasFailure()) {
			processPendingFailureLocked();
		} else {
			m_lastError.store(normalizeFailure(E_FAIL), std::memory_order_release);
		}
		voice->close();
		backend.reset();
		return invalidHandle();
	}

	VoiceRecord &record = m_voices[index];
	record.backend = std::move(backend);
	record.voice = std::move(voice);
	record.monoExpandedToStereo = false;
	record.generation = m_nextHandleGeneration++;
	if (m_nextHandleGeneration == 0) {
		m_nextHandleGeneration = 1;
	}
	return XAudio2PcmVoiceHandle {
		static_cast<std::uint32_t>(index),
		record.generation
	};
}

bool XAudio2AudioService::destroyVoice(XAudio2PcmVoiceHandle handle) noexcept
{
	rts::frame_timing::Scope timing(rts::frame_timing::AudioVoiceDestroy);
	if (m_executionOwner) return m_executionOwner->destroyVoice(handle);
	std::lock_guard<std::mutex> lock(m_mutex);
	processPendingFailureLocked();
	const XAudio2AudioServiceState currentState = m_state.load(std::memory_order_acquire);
	if (currentState == XAudio2AudioServiceState::CLOSED
		|| currentState == XAudio2AudioServiceState::QUIESCING
		|| !isHandleOwnedLocked(handle)) {
		return false;
	}

	VoiceRecord &record = m_voices[handle.index];
	record.voice->close();
	const HRESULT voiceFailure = record.voice->getLastError();
	record.voice.reset();
	record.backend.reset();
	record.generation = 0;
	record.monoExpandedToStereo = false;
	if (FAILED(voiceFailure)) {
		m_lastError.store(voiceFailure, std::memory_order_release);
		return false;
	}
	return true;
}

AudioPcmSubmitResult XAudio2AudioService::submit(XAudio2PcmVoiceHandle handle, AudioPcmChunk &&chunk) noexcept
{
	if (m_executionOwner) return m_executionOwner->submit(handle, std::move(chunk));
	std::lock_guard<std::mutex> lock(m_mutex);
	processPendingFailureLocked();
	const XAudio2AudioServiceState currentState = m_state.load(std::memory_order_acquire);
	if ((currentState != XAudio2AudioServiceState::RUNNING
			&& currentState != XAudio2AudioServiceState::FAILED)
		|| !isHandleOwnedLocked(handle)) {
		chunk = {};
		return AudioPcmSubmitResult::DROPPED;
	}
	if (currentState == XAudio2AudioServiceState::FAILED) {
		chunk = {};
		return AudioPcmSubmitResult::FAILED;
	}
	VoiceRecord &record = m_voices[handle.index];
	const bool monoExpandedToStereo = chunk.sourceChannels == 1 && chunk.channels == 2;
	const AudioPcmSubmitResult result = record.voice->submit(std::move(chunk));
	if (result == AudioPcmSubmitResult::ACCEPTED) {
		record.monoExpandedToStereo = monoExpandedToStereo;
	}
	return result;
}

AudioPcmSubmitResult XAudio2AudioService::submitRetained(
	XAudio2PcmVoiceHandle handle, AudioPcmChunk &chunk) noexcept
{
	if (m_executionOwner) return m_executionOwner->submitRetained(handle, chunk);
	std::lock_guard<std::mutex> lock(m_mutex);
	processPendingFailureLocked();
	const XAudio2AudioServiceState currentState = m_state.load(std::memory_order_acquire);
	if (currentState == XAudio2AudioServiceState::FAILED) {
		chunk = {};
		return AudioPcmSubmitResult::FAILED;
	}
	if (currentState != XAudio2AudioServiceState::RUNNING || !isHandleOwnedLocked(handle)) {
		chunk = {};
		return AudioPcmSubmitResult::FAILED;
	}
	VoiceRecord &record = m_voices[handle.index];
	const bool voiceFailed = record.voice->isFailed();
	if (!record.voice->isOpen() || voiceFailed) {
		chunk = {};
		return AudioPcmSubmitResult::FAILED;
	}
	const bool monoExpandedToStereo = chunk.sourceChannels == 1 && chunk.channels == 2;
	const AudioPcmSubmitResult result = record.voice->submitRetained(chunk);
	if (result == AudioPcmSubmitResult::ACCEPTED) {
		record.monoExpandedToStereo = monoExpandedToStereo;
		return result;
	}
	return result;
}

bool XAudio2AudioService::canVoiceAccept(XAudio2PcmVoiceHandle handle,
	std::size_t submissions) const noexcept
{
	if (m_executionOwner) return m_executionOwner->canVoiceAccept(handle, submissions);
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_state.load(std::memory_order_acquire) == XAudio2AudioServiceState::RUNNING
		&& !m_failurePublication.hasFailure() && isHandleOwnedLocked(handle)
		&& m_voices[handle.index].voice->canAccept(submissions);
}

bool XAudio2AudioService::resetVoice(XAudio2PcmVoiceHandle handle, std::uint64_t generation) noexcept
{
	if (m_executionOwner) return m_executionOwner->resetVoice(handle, generation);
	std::lock_guard<std::mutex> lock(m_mutex);
	processPendingFailureLocked();
	const XAudio2AudioServiceState currentState = m_state.load(std::memory_order_acquire);
	if ((currentState != XAudio2AudioServiceState::RUNNING
			&& currentState != XAudio2AudioServiceState::FAILED)
		|| !isHandleOwnedLocked(handle)) {
		return false;
	}
	m_voices[handle.index].monoExpandedToStereo = false;
	m_voices[handle.index].voice->reset(generation);
	return true;
}

XAudio2PcmVoice *XAudio2AudioService::prepareVoiceService(XAudio2PcmVoiceHandle handle) noexcept
{
	processPendingFailureLocked();
	const XAudio2AudioServiceState currentState = m_state.load(std::memory_order_acquire);
	if ((currentState != XAudio2AudioServiceState::RUNNING
			&& currentState != XAudio2AudioServiceState::FAILED)
		|| !isHandleOwnedLocked(handle)) {
		return nullptr;
	}
	return m_voices[handle.index].voice.get();
}

bool XAudio2AudioService::serviceVoice(XAudio2PcmVoiceHandle handle) noexcept
{
	if (m_executionOwner) return m_executionOwner->serviceVoice(handle);
	std::lock_guard<std::mutex> lock(m_mutex);
	XAudio2PcmVoice *voice = prepareVoiceService(handle);
	if (!voice) return false;
	voice->service();
	return true;
}

bool XAudio2AudioService::serviceOwnerVoice(XAudio2PcmVoiceHandle handle, VoiceSnapshot &status,
	std::size_t *slotEnd) noexcept
{
	// The process owner's private serial instance is never exposed to
	// producers. The owner alone accesses its records and queue storage,
	// and no other command executes until this pump returns. Engine and
	// voice callbacks retain the same atomic publication and FIFO protocol.
	// A false result requests ordinary completion delivery and readback,
	// never a second service call.
	if (m_executionOwner) {
		serviceVoice(handle);
		return false;
	}
	XAudio2PcmVoice *voice = prepareVoiceService(handle);
	if (!voice || !voice->serviceAndMeasure(status.buffers, status.bytes, slotEnd)) return false;
	collectVoiceStatus(*voice, status, true);
	return true;
}

bool XAudio2AudioService::setVoiceVolume(XAudio2PcmVoiceHandle handle, float volume) noexcept
{
	if (m_executionOwner) return m_executionOwner->setVoiceVolume(handle, volume);
	std::lock_guard<std::mutex> lock(m_mutex);
	processPendingFailureLocked();
	const XAudio2AudioServiceState currentState = m_state.load(std::memory_order_acquire);
	if ((currentState != XAudio2AudioServiceState::RUNNING
			&& currentState != XAudio2AudioServiceState::FAILED)
		|| !isHandleOwnedLocked(handle)) {
		return false;
	}
	return m_voices[handle.index].voice->setVolume(volume);
}

bool XAudio2AudioService::setVoiceSpatialization(XAudio2PcmVoiceHandle handle,
	const XAudio2SpatializationPose &listenerPose,
	const XAudio2SpatializationPose &emitterPose) noexcept
{
	if (m_executionOwner) return m_executionOwner->setVoiceSpatialization(handle, listenerPose, emitterPose);
	std::lock_guard<std::mutex> lock(m_mutex);
	processPendingFailureLocked();
	if (m_state.load(std::memory_order_acquire) != XAudio2AudioServiceState::RUNNING
		|| !isHandleOwnedLocked(handle)) {
		return false;
	}
	if (!m_spatializationReady) {
		return true;
	}
	if (!isFinitePose(listenerPose) || !isFinitePose(emitterPose)) {
		return false;
	}

	X3DAUDIO_LISTENER listener = {};
	listener.Position = makeVector(listenerPose.position);
	listener.OrientFront = makeVector(listenerPose.front);
	listener.OrientTop = makeVector(listenerPose.top);

	float channelAzimuths[2] = { 0.0f, 0.0f };
	X3DAUDIO_DISTANCE_CURVE_POINT unityPoints[2] = {
		{ 0.0f, 1.0f },
		{ 1.0f, 1.0f }
	};
	X3DAUDIO_DISTANCE_CURVE unityCurve = { unityPoints, 2 };
	X3DAUDIO_EMITTER emitter = {};
	emitter.Position = makeVector(emitterPose.position);
	emitter.OrientFront = makeVector(emitterPose.front);
	emitter.OrientTop = makeVector(emitterPose.top);
	emitter.ChannelCount = 2;
	emitter.ChannelRadius = 0.0f;
	emitter.pChannelAzimuths = channelAzimuths;
	emitter.pVolumeCurve = &unityCurve;
	emitter.CurveDistanceScaler = 1.0f;
	emitter.DopplerScaler = 1.0f;

	std::array<float, 2 * XAUDIO2_MAX_AUDIO_CHANNELS> matrix = {};
	X3DAUDIO_DSP_SETTINGS settings = {};
	settings.SrcChannelCount = 2;
	settings.DstChannelCount = m_outputDetails.channelCount;
	settings.pMatrixCoefficients = matrix.data();
	const bool normalizeExpandedMono = m_voices[handle.index].monoExpandedToStereo;
	if (normalizeExpandedMono && m_outputDetails.channelCount == 2
		&& m_outputDetails.channelMask == SPEAKER_STEREO) {
		makeLegacyStereoPointMatrix(listenerPose, emitterPose, matrix.data());
	} else {
		X3DAudioCalculate(m_x3dHandle, &listener, &emitter,
			X3DAUDIO_CALCULATE_MATRIX, &settings);
	}
	const std::size_t coefficientCount = static_cast<std::size_t>(settings.SrcChannelCount)
		* settings.DstChannelCount;
	for (std::size_t index = 0; index < coefficientCount; ++index) {
		if (!std::isfinite(matrix[index])) {
			return false;
		}
		if (normalizeExpandedMono) {
			// Native decoding expands legacy mono point sources to two identical
			// PCM channels. X3DAudio treats them as independent emitters, so retain
			// the original mono level without attenuating genuine stereo assets.
			matrix[index] *= 0.5f;
		}
	}
	return m_voices[handle.index].voice->setOutputMatrix(settings.SrcChannelCount,
		settings.DstChannelCount, matrix.data());
}

bool XAudio2AudioService::setVoiceFrequencyRatio(XAudio2PcmVoiceHandle handle, float ratio) noexcept
{
	if (m_executionOwner) return m_executionOwner->setVoiceFrequencyRatio(handle, ratio);
	std::lock_guard<std::mutex> lock(m_mutex);
	processPendingFailureLocked();
	if (m_state.load(std::memory_order_acquire) != XAudio2AudioServiceState::RUNNING
		|| !isHandleOwnedLocked(handle)) {
		return false;
	}
	const bool changed = m_voices[handle.index].voice->setFrequencyRatio(ratio);
	processPendingFailureLocked();
	return changed && m_state.load(std::memory_order_acquire) == XAudio2AudioServiceState::RUNNING;
}

bool XAudio2AudioService::pauseVoice(XAudio2PcmVoiceHandle handle) noexcept
{
	if (m_executionOwner) return m_executionOwner->pauseVoice(handle);
	std::lock_guard<std::mutex> lock(m_mutex);
	processPendingFailureLocked();
	const XAudio2AudioServiceState currentState = m_state.load(std::memory_order_acquire);
	if ((currentState != XAudio2AudioServiceState::RUNNING
			&& currentState != XAudio2AudioServiceState::FAILED)
		|| !isHandleOwnedLocked(handle)) {
		return false;
	}
	return m_voices[handle.index].voice->pause();
}

bool XAudio2AudioService::resumeVoice(XAudio2PcmVoiceHandle handle) noexcept
{
	if (m_executionOwner) return m_executionOwner->resumeVoice(handle);
	std::lock_guard<std::mutex> lock(m_mutex);
	processPendingFailureLocked();
	const XAudio2AudioServiceState currentState = m_state.load(std::memory_order_acquire);
	if ((currentState != XAudio2AudioServiceState::RUNNING
			&& currentState != XAudio2AudioServiceState::FAILED)
		|| !isHandleOwnedLocked(handle)) {
		return false;
	}
	return m_voices[handle.index].voice->resume();
}

bool XAudio2AudioService::stopVoice(XAudio2PcmVoiceHandle handle) noexcept
{
	if (m_executionOwner) return m_executionOwner->stopVoice(handle);
	std::lock_guard<std::mutex> lock(m_mutex);
	processPendingFailureLocked();
	const XAudio2AudioServiceState currentState = m_state.load(std::memory_order_acquire);
	if ((currentState != XAudio2AudioServiceState::RUNNING
			&& currentState != XAudio2AudioServiceState::FAILED)
		|| !isHandleOwnedLocked(handle)) {
		return false;
	}
	return m_voices[handle.index].voice->stop();
}

XAudio2AudioService::VoiceSnapshot XAudio2AudioService::readOwnerVoice(
	XAudio2PcmVoiceHandle handle, bool combined, bool exclusive) const noexcept
{
	VoiceSnapshot status;
	if (exclusive && !m_executionOwner) {
		// As in serviceOwnerVoice, the caller is the only thread with
		// access to this service's records, including between commands.
		if (isHandleOwnedLocked(handle))
			collectVoiceStatus(*m_voices[handle.index].voice, status, false);
		return status;
	}
	if (!combined || m_executionOwner) {
		status.open = isVoiceOpen(handle);
		status.failed = isVoiceFailed(handle);
		status.drained = isVoiceDrained(handle);
		status.accepting = canVoiceAccept(handle, 0);
		status.error = getVoiceLastError(handle);
		getVoiceBufferedState(handle, status.buffers, status.bytes);
		getVoicePlayedSample(handle, status.sample);
		return status;
	}

	// The process owner holds a private serial service. Pin its generation
	// and queue once, in ordinary service -> voice lock order. Callbacks can
	// still publish failure and playback progress, so preserve the individual
	// readiness probes and their order, including the engine failure check.
	std::lock_guard<std::mutex> serviceLock(m_mutex);
	if (!isHandleOwnedLocked(handle)) return status;
	const XAudio2PcmVoice &voice = *m_voices[handle.index].voice;
	std::lock_guard<std::mutex> voiceLock(voice.m_mutex);
	collectVoiceStatus(voice, status, false);
	return status;
}

void XAudio2AudioService::collectVoiceStatus(const XAudio2PcmVoice &voice, VoiceSnapshot &status,
	bool measured) const noexcept
{
	status.open = voice.isOpen();
	status.failed = voice.isFailed();
	const bool canDrain = voice.readyLocked();
	status.accepting = isOpen() && voice.readyLocked(); // canAccept(0), even when full
	status.error = voice.getLastError();
	// Only service reclaims slots. A completed callback still occupies its
	// buffer until then, for both the drained and the byte-count queries.
	if (!measured) voice.getBufferedStateLocked(status.buffers, status.bytes);
	status.drained = canDrain && status.buffers == 0;
	voice.getPlayedSample(status.sample);
}

bool XAudio2AudioService::isVoiceOpen(XAudio2PcmVoiceHandle handle) const noexcept
{
	if (m_executionOwner) return m_executionOwner->isVoiceOpen(handle);
	std::lock_guard<std::mutex> lock(m_mutex);
	return isHandleOwnedLocked(handle) && m_voices[handle.index].voice->isOpen();
}

bool XAudio2AudioService::isVoiceFailed(XAudio2PcmVoiceHandle handle) const noexcept
{
	if (m_executionOwner) return m_executionOwner->isVoiceFailed(handle);
	std::lock_guard<std::mutex> lock(m_mutex);
	return isHandleOwnedLocked(handle) && m_voices[handle.index].voice->isFailed();
}

bool XAudio2AudioService::isVoiceDrained(XAudio2PcmVoiceHandle handle) const noexcept
{
	if (m_executionOwner) return m_executionOwner->isVoiceDrained(handle);
	std::lock_guard<std::mutex> lock(m_mutex);
	return isHandleOwnedLocked(handle) && m_voices[handle.index].voice->isDrained();
}

HRESULT XAudio2AudioService::getVoiceLastError(XAudio2PcmVoiceHandle handle) const noexcept
{
	if (m_executionOwner) return m_executionOwner->getVoiceLastError(handle);
	std::lock_guard<std::mutex> lock(m_mutex);
	return isHandleOwnedLocked(handle) ? m_voices[handle.index].voice->getLastError() : E_HANDLE;
}

bool XAudio2AudioService::getVoicePlayedSample(XAudio2PcmVoiceHandle handle,
	std::int64_t &sample) const noexcept
{
	if (m_executionOwner) return m_executionOwner->getVoicePlayedSample(handle, sample);
	std::lock_guard<std::mutex> lock(m_mutex);
	return isHandleOwnedLocked(handle) && m_voices[handle.index].voice->getPlayedSample(sample);
}

bool XAudio2AudioService::tryPopCompletion(XAudio2AudioCompletion &completion) noexcept
{
	if (m_executionOwner) return m_executionOwner->tryPopCompletion(completion);
	std::lock_guard<std::mutex> lock(m_mutex);
	for (std::size_t index = 0; index < m_voices.size(); ++index) {
		VoiceRecord &record = m_voices[index];
		if (record.voice == nullptr) {
			continue;
		}
		XAudio2PcmCompletionRecord voiceCompletion;
		if (!record.voice->tryPopCompletion(voiceCompletion)) {
			continue;
		}
		completion.voice = XAudio2PcmVoiceHandle {
			static_cast<std::uint32_t>(index),
			record.generation
		};
		completion.generation = voiceCompletion.generation;
		completion.sequence = voiceCompletion.sequence;
		completion.endSample = voiceCompletion.endSample;
		return true;
	}
	return false;
}

void XAudio2AudioService::discardCompletions() noexcept
{
	if (m_executionOwner) { m_executionOwner->discardCompletions(); return; }
	std::lock_guard<std::mutex> lock(m_mutex);
	for (VoiceRecord &record : m_voices) {
		if (record.voice == nullptr) {
			continue;
		}
		XAudio2PcmCompletionRecord completion;
		while (record.voice->tryPopCompletion(completion)) {
		}
	}
}

bool XAudio2AudioService::tryPopCompletion(XAudio2PcmVoiceHandle handle,
	XAudio2AudioCompletion &completion) noexcept
{
	if (m_executionOwner) return m_executionOwner->tryPopCompletion(handle, completion);
	std::lock_guard<std::mutex> lock(m_mutex);
	if (!isHandleOwnedLocked(handle)) return false;
	XAudio2PcmCompletionRecord record;
	if (!m_voices[handle.index].voice->tryPopCompletion(record)) return false;
	completion = { handle, record.generation, record.sequence, record.endSample };
	return true;
}

void XAudio2AudioService::discardCompletions(XAudio2PcmVoiceHandle handle) noexcept
{
	if (m_executionOwner) { m_executionOwner->discardCompletions(handle); return; }
	XAudio2AudioCompletion completion;
	while (tryPopCompletion(handle, completion)) {}
}

bool XAudio2AudioService::getVoiceBufferedState(XAudio2PcmVoiceHandle handle,
	std::size_t &buffers, std::size_t &bytes) const noexcept
{
	if (m_executionOwner) return m_executionOwner->getVoiceBufferedState(handle, buffers, bytes);
	std::lock_guard<std::mutex> lock(m_mutex);
	buffers = bytes = 0;
	if (!isHandleOwnedLocked(handle)) return false;
	m_voices[handle.index].voice->getBufferedState(buffers, bytes);
	return true;
}

void XAudio2AudioService::serviceVoices() noexcept
{
	if (m_executionOwner) { m_executionOwner->serviceVoices(); return; }
	std::lock_guard<std::mutex> lock(m_mutex);
	processPendingFailureLocked();
	const XAudio2AudioServiceState currentState = m_state.load(std::memory_order_acquire);
	if (currentState != XAudio2AudioServiceState::RUNNING
		&& currentState != XAudio2AudioServiceState::FAILED) {
		return;
	}
	for (VoiceRecord &record : m_voices) {
		if (record.voice != nullptr) {
			record.voice->service();
		}
	}
}

void XAudio2AudioService::criticalErrorThunk(void *context, HRESULT error) noexcept
{
	XAudio2AudioService *service = static_cast<XAudio2AudioService *>(context);
	if (service == nullptr) {
		return;
	}
	// The publication CAS is the callback's first observable action.  Owner
	// transactions compete with this same word, so a callback that began before
	// their commit cannot be lost behind a separate state/sequence read.
	service->m_failurePublication.publish(error);
	const XAudio2AudioServiceState currentState = service->m_state.load(std::memory_order_acquire);
	if (currentState == XAudio2AudioServiceState::CLOSED
		|| currentState == XAudio2AudioServiceState::QUIESCING) {
		return;
	}
	XAudio2AudioServiceState expectedState = currentState;
	while (expectedState != XAudio2AudioServiceState::CLOSED
		&& expectedState != XAudio2AudioServiceState::QUIESCING
		&& expectedState != XAudio2AudioServiceState::FAILED) {
		if (service->m_state.compare_exchange_weak(expectedState,
				XAudio2AudioServiceState::FAILED, std::memory_order_acq_rel,
				std::memory_order_acquire)) {
			break;
		}
	}
}
