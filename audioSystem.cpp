
#include "audioSystem.h"

extern logger glbTheLogger;

static std::deque<float> audioQueue;
static std::mutex audioQueueMutex;

//

DWORD CALLBACK StreamProc(HSTREAM handle, float* buffer, DWORD length, void* user)
{
	user = user;
	handle = handle;

	const unsigned int numFloats = length / sizeof(float);

	std::lock_guard<std::mutex> lock(audioQueueMutex);

	unsigned int pos = 0;
	while ((pos + 1 < numFloats) && (audioQueue.size() >= 2))
	{
		buffer[pos] = audioQueue[0];
		buffer[pos + 1] = audioQueue[1];
		audioQueue.pop_front();
		audioQueue.pop_front();
		pos += 2;
	}

	// not enough samples: fill with silence
	for (;pos < numFloats;pos++)
	{
		buffer[pos] = 0;
	}

	return length;
}

audioSystem::audioSystem()
{
	if (HIWORD(BASS_GetVersion()) != BASSVERSION)
	{
		glbTheLogger.logMsg("Incorrect bass.dll version");
		return;
	}

	// small update period and buffer, so the audio callback drains the queue in small chunks
	BASS_SetConfig(BASS_CONFIG_UPDATEPERIOD, 10);
	BASS_SetConfig(BASS_CONFIG_BUFFER, 100);

	if (!BASS_Init(-1, 44100, 0, 0, NULL))
	{
		glbTheLogger.logMsg("Could not init BASS audio library");
		return;
	}

	BASS_INFO info;
	BASS_GetInfo(&info);
	sampleRate = (float)info.freq;

	// the DSP output (32kHz) is resampled to this rate (pushDSPSample): sampleRate/framesPerSecond samples per emulated frame.
	// The emulation is paced on the audio queue (see main loop), so the music tempo doesn't depend on the display

	stream = BASS_StreamCreate(info.freq, 2, BASS_SAMPLE_FLOAT, (STREAMPROC*)StreamProc, NULL);
	BASS_ChannelPlay(stream, FALSE);

	audioSystemInited = true;
	glbTheLogger.logMsg("Audio system inited; sample rate: "+std::to_string((int)sampleRate));
}

void audioSystem::feedAudiobuf(float l, float r)
{
	std::lock_guard<std::mutex> lock(audioQueueMutex);

	// when the emulation runs unthrottled, more samples are produced than played: drop the extra ones (a few frames are kept)
	if (fastForward && (audioQueue.size() >= (size_t)(sampleRate / framesPerSecond * 4) * 2))
	{
		return;
	}

	if (outputAudio)
	{
		audioQueue.push_back(l);
		audioQueue.push_back(r);
	}
	else
	{
		audioQueue.push_back(0);
		audioQueue.push_back(0);
	}
}

unsigned int audioSystem::getQueuedFrames()
{
	std::lock_guard<std::mutex> lock(audioQueueMutex);
	return (unsigned int)(audioQueue.size() / 2);
}

// drops the queued samples (e.g. after loading a state, so the old audio isn't played)
void audioSystem::flush()
{
	std::lock_guard<std::mutex> lock(audioQueueMutex);
	audioQueue.clear();

	// and the resampler history, so nothing of the old audio is interpolated with the new one
	for (int i = 0;i < 4;i++) { histL[i] = 0.0f; histR[i] = 0.0f; }
	resamplePos = 0.0;
}

audioSystem::~audioSystem()
{
	BASS_Free();
}
