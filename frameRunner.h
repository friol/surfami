
#ifndef FRAMERUNNER_H
#define FRAMERUNNER_H

#include <algorithm>
#include "cpu5a22.h"
#include "mmu.h"
#include "ppu.h"
#include "apu.h"
#include "audioSystem.h"

// Runs the machine one video frame at a time on the master clock, like the real hardware:
// - every CPU instruction takes 6 master clocks per CPU cycle, plus the extra ones of slow memory accesses and DMA (see mmu);
//   on every scanline the CPU also stops for 40 master clocks (DRAM refresh)
// - the PPU advances by the same master clocks (in units of 6, its internal counter)
// - the APU (SPC700 at 1.024MHz) runs for the same time, its timers and DSP every 2 of its cycles. It is brought up to date
//   after every instruction, and also in the middle of one when the CPU accesses the APU ports: the port handshakes
//   between the two CPUs can have very small margins (e.g. ActRaiser)
// - the SuperFX, if the cartridge has one, runs for the same time
// so video and audio keep the hardware ratio whatever the code executed

class frameRunner
{
private:

	long long cpuClock = 0;     // master clocks emulated so far
	long long apuClock = 0;     // master clocks the APU has been run for
	double spcCyclesDue = 0.0;  // SPC700 cycles to run to reach apuClock
	int spcCyclesToStep = 0;    // SPC700 cycles towards the next apu::step
	int masterClocksToPPU = 0;  // master clocks not yet given to the PPU (less than 6)
	int lastScanline = 0;       // to detect a new scanline (DRAM refresh)

	// runs the APU up to the master clock "until"
	void syncAPU(long long until, apu& theAPU, audioSystem& theAudioSys)
	{
		theAPU.setCPUTime((double)until);
		if (until <= apuClock) return;
		const double masterPerSpcCycle = audioSystem::masterClock / (audioSystem::spcClock * spcClockScale);
		spcCyclesDue += (until - apuClock) / masterPerSpcCycle;
		apuClock = until;

		while (spcCyclesDue > 0.0)
		{
			// the instruction starts spcCyclesDue cycles before "until"; its port writes happen on its last cycle
			const double start = (double)until - spcCyclesDue * masterPerSpcCycle;
			// the accesses of an instruction happen on its last cycles: if that is after "until" it runs at the next sync,
			// so it sees a port written by the CPU while it was already under way (the SPC700 polls with a read
			// on its last cycle, e.g. Rendering Ranger R2 that clears its commands right after the SPC answers)
			const int expected = theAPU.expectedCycles();
			if ((expected > 0) && ((start + (expected - 1) * masterPerSpcCycle) > (double)until)) break;
			theAPU.beginInstruction(start);
			int spcCycles = theAPU.stepOne();
			if (spcCycles <= 0) spcCycles = 2; // unknown opcode (logged): keep the clocks going
			theAPU.endInstruction(start + (spcCycles - 1) * masterPerSpcCycle);
			spcCyclesDue -= spcCycles;

			spcCyclesToStep += spcCycles;
			while (spcCyclesToStep >= 2)
			{
				theAPU.step(theAudioSys);
				spcCyclesToStep -= 2;
			}
		}
	}

	// advances PPU and APU by masterClocks; returns true if the PPU completed a frame
	bool advanceClocks(int masterClocks, cpu5a22& theCPU, mmu& theMMU, ppu& thePPU, apu& theAPU, audioSystem& theAudioSys)
	{
		bool frameEnded = false;
		cpuClock += masterClocks;

		// the PPU handles at most one scanline per step: a long DMA is given to it in pieces
		masterClocksToPPU += masterClocks;
		while (masterClocksToPPU >= 6)
		{
			const int units = (std::min)(masterClocksToPPU / 6, 64);
			if (thePPU.step(units, theMMU, theCPU)) frameEnded = true;
			masterClocksToPPU -= units * 6;
		}

		syncAPU(cpuClock, theAPU, theAudioSys);
		// the SuperFX runs in parallel: its IRQ must reach the CPU even if the CPU doesn't access it
		theMMU.syncCoprocessors(cpuClock);
		return frameEnded;
	}

	// master clock of an access elapsedInInstruction clocks into the current instruction: the DRAM refresh is applied
	// after the instruction, but on the hardware it stops the CPU at its position, delaying the accesses that follow it
	long long accessClock(int elapsedInInstruction, ppu& thePPU)
	{
		long long t = cpuClock + elapsedInInstruction;
		if (thePPU.getCurrentScanline() != lastScanline)
		{
			const int pos = thePPU.getInternalCyclesCounter() * 6 + masterClocksToPPU;
			if ((pos < dramRefreshPosition) && ((pos + elapsedInInstruction) > dramRefreshPosition)) t += dramRefreshMasterClocks;
		}
		return t;
	}

	// one CPU instruction (already executed) of masterClocks, with the DRAM refresh once per scanline, at about
	// master clock 538 of the line (H~134), as on the hardware
	bool advanceInstruction(int masterClocks, cpu5a22& theCPU, mmu& theMMU, ppu& thePPU, apu& theAPU, audioSystem& theAudioSys)
	{
		bool frameEnded = advanceClocks(masterClocks, theCPU, theMMU, thePPU, theAPU, theAudioSys);
		if ((thePPU.getCurrentScanline() != lastScanline) &&
			((thePPU.getInternalCyclesCounter() * 6 + masterClocksToPPU) >= dramRefreshPosition))
		{
			lastScanline = thePPU.getCurrentScanline();
			if (advanceClocks(dramRefreshMasterClocks, theCPU, theMMU, thePPU, theAPU, theAudioSys)) frameEnded = true;
		}
		return frameEnded;
	}

public:

	double spcClockScale = 1.0; // tests only: SPC700 faster or slower than the real one

	// the CPU is halted for 40 master clocks on every scanline while the WRAM is refreshed
	static const int dramRefreshMasterClocks = 40;
	static const int dramRefreshPosition = 538;

	// safety cap: a frame (~70000 CPU cycles PAL) never takes this many instructions, unless the CPU stops advancing the clock
	static const int maxInstructionsPerFrame = 200000;

	void reset() { cpuClock = 0; apuClock = 0; spcCyclesDue = 0.0; spcCyclesToStep = 0; masterClocksToPPU = 0; lastScanline = 0; }

	// after loading a state: the states are saved between frames, at the start of line 0 before its DRAM refresh, which
	// must still happen (a runner just created would skip it, and run 40 master clocks off from the run the state comes from)
	void stateLoaded() { lastScanline = -1; }

	// returns false if the CPU stopped (unknown opcode)
	bool runFrame(cpu5a22& theCPU, mmu& theMMU, ppu& thePPU, apu& theAPU, audioSystem& theAudioSys, unsigned long int& totCPUCycles)
	{
		// APU port accesses: the APU catches up to that moment of the instruction
		theMMU.setAPUSync([&](int elapsedInInstruction) { syncAPU(accessClock(elapsedInInstruction, thePPU), theAPU, theAudioSys); });
		// coprocessors (DSP-1) run for the time elapsed up to the access
		theMMU.setMasterClockSource([&]() { return cpuClock + theMMU.getElapsedInInstruction(); });

		bool frameEnded = false;
		bool ok = true;
		for (int inst = 0;(!frameEnded) && (inst < maxInstructionsPerFrame);inst++)
		{
			theMMU.startInstructionTiming();
			const int cycs = theCPU.stepOne();
			if (cycs == -1) { ok = false; break; }
			totCPUCycles += cycs;

			frameEnded = advanceInstruction(cycs * 6 + theMMU.getExtraMasterClocks(), theCPU, theMMU, thePPU, theAPU, theAudioSys);
		}

		// outside of runFrame (debugger, single steps) the APU is not synchronized this way
		theMMU.setAPUSync(nullptr);
		theMMU.setMasterClockSource(nullptr);
		return ok;
	}

	// tests only: one instruction already executed by the caller. The first call installs the same APU port sync and
	// coprocessor clock as runFrame, so stepping one instruction at a time behaves exactly like runFrame
	bool advanceForTest(int masterClocks, cpu5a22& theCPU, mmu& theMMU, ppu& thePPU, apu& theAPU, audioSystem& theAudioSys)
	{
		if (!testSyncInstalled)
		{
			theMMU.setAPUSync([&](int elapsedInInstruction) { syncAPU(accessClock(elapsedInInstruction, thePPU), theAPU, theAudioSys); });
			theMMU.setMasterClockSource([&]() { return cpuClock + theMMU.getElapsedInInstruction(); });
			testSyncInstalled = true;
		}
		return advanceInstruction(masterClocks, theCPU, theMMU, thePPU, theAPU, theAudioSys);
	}

private:
	bool testSyncInstalled = false;
public:
};

#endif
