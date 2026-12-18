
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

	// SNES clocks. The APU (SPC700) runs at 1.024MHz whatever the video standard, apu::step (timers, DSP) every 2 of its cycles.
	// The main loop emulates one video frame at a time and runs the APU for the same master clocks, so audio and video
	// keep the hardware ratio
	static constexpr double spcClock = 1024000.0;
	static constexpr float apuStepsPerSecond = (float)(spcClock / 2);
	static inline double masterClock = 21477272.0;  // NTSC; 21281370 PAL
	static inline float framesPerSecond = 60.0f;    // video frames per second: ~60 NTSC (262 lines), ~50 PAL (312 lines)
	static void setVideoStandard(int standard)
	{
		masterClock = (standard == 1) ? 21281370.0 : 21477272.0;
		// a scanline is 227 PPU units of 6 master clocks, as in the PPU
		framesPerSecond = (float)(masterClock / (227.0 * 6.0 * ((standard == 1) ? 312.0 : 262.0)));
	}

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
