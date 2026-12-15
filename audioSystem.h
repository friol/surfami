
#ifndef AUDIOSYSTEM_H
#define AUDIOSYSTEM_H

#include <deque>
#include <mutex>
#include <vector>
#include <iomanip>
#include <sstream>
#include "bass/bass.h"
#include "apu.h"
#include "logger.h"

class apu;

class audioSystem
{
private:

	bool outputAudio = true;
	bool fastForward = false;
	unsigned int bufPos = 0;
	
	const unsigned int audioBufLen = 1024;
	float audioBuf[1024*2];
	float tmpbuf[4096*4];
	
	HSTREAM stream;
	std::vector<float> audioStream;

public:

	static const int apuStepsPerFrame = 16666 / 2; // the main loop runs 16666 CPU instructions per frame, one APU step every 2
	static constexpr float framesPerSecond = 60.0f;

	bool audioSystemInited = false;
	float sampleRate = 0;
	float internalAudioInc = 1.0;

	audioSystem();
	void setAudioOutput(bool v) { outputAudio = v; }
	void setFastForward(bool v) { fastForward = v; }
	void feedAudiobuf(float l, float r);
	unsigned int getQueuedFrames();
	void flush();
	~audioSystem();
};

#endif
