#include "AudioDevice/AudioManagerFactory.h"

#include "AudioDevice/NullAudioManager.h"
#include "XAudio2AudioDevice/XAudio2AudioManager.h"

namespace AudioManagerFactory
{
	AudioManager *create(Bool dummy)
	{
		if (dummy) {
			return NEW NullAudioManager;
		}
		return NEW XAudio2AudioManager;
	}
#if defined(_WIN64)
	AudioManager *createZeroHour(Bool dummy)
	{
		if (dummy) return create(dummy);
		// The native audio library itself is shared between titles.
		return NEW XAudio2AudioManager(nullptr, nullptr, true);
	}
#endif
}
