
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
	// The real clock is not exactly 1.024MHz (ceramic resonator): consoles run ~1.0245-1.0255MHz (the DSP at ~32040Hz, as bsnes assumes).
	// Streaming code that relies on the exact CPU/SPC700 phase (Earthworm Jim 2 voice samples) only works with a slightly faster
	// SPC700 than the nominal one; compared with a bsnes recording, 1.0025 reproduces the notes (nominal clock: truncated and distorted).
	static constexpr double spcClock = 1024000.0 * 1.0025;
	static inline double masterClock = 21477272.0;  // NTSC; 21281370 PAL
	static inline float framesPerSecond = 60.0f;    // video frames per second: ~60 NTSC (262 lines), ~50 PAL (312 lines)
	static void setVideoStandard(int standard)
	{
		masterClock = (standard == 1) ? 21281370.0 : 21477272.0;
		// a line is 1364 master clocks; in NTSC (without interlace) every other frame is 4 master clocks shorter
		framesPerSecond = (float)(masterClock / ((standard == 1) ? (1364.0 * 312.0) : (1364.0 * 262.0 - 2.0)));
	}

	bool audioSystemInited = false;
	float sampleRate = 0;

	// the S-DSP produces a sample every 32 SPC700 cycles (~32000 per second)
	static constexpr double dspSampleRate = spcClock / 32.0;

	audioSystem();
	void setAudioOutput(bool v) { outputAudio = v; }
	void setFastForward(bool v) { fastForward = v; }
	void feedAudiobuf(float l, float r);

	// a DSP sample (32kHz): resampled to sampleRate with a 4 point Hermite interpolation, the result goes to feedAudiobuf
	void pushDSPSample(short int l, short int r)
	{
		for (int i = 0;i < 3;i++) { histL[i] = histL[i + 1]; histR[i] = histR[i + 1]; }
		histL[3] = l / 32768.0f;
		histR[3] = r / 32768.0f;

		// output samples between histX[1] and histX[2] (one input sample of latency)
		const double step = dspSampleRate / sampleRate;
		while (resamplePos < 1.0)
		{
			const float t = (float)resamplePos;
			feedAudiobuf(hermite(histL, t), hermite(histR, t));
			resamplePos += step;
		}
		resamplePos -= 1.0;
	}

private:

	float histL[4] = {}, histR[4] = {};
	double resamplePos = 0.0;

	static float hermite(const float* x, float t)
	{
		const float c1 = 0.5f * (x[2] - x[0]);
		const float c2 = x[0] - 2.5f * x[1] + 2.0f * x[2] - 0.5f * x[3];
		const float c3 = 0.5f * (x[3] - x[0]) + 1.5f * (x[1] - x[2]);
		const float y = ((c3 * t + c2) * t + c1) * t + x[1];
		return (y > 1.0f) ? 1.0f : ((y < -1.0f) ? -1.0f : y);
	}

public:
	unsigned int getQueuedFrames();
	void flush();
	~audioSystem();
};

#endif
