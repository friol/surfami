
#ifndef NECDSP_H
#define NECDSP_H

#include <vector>
#include <string>
#include "stateSerializer.h"

// NEC uPD7725: the DSP inside the DSP-1 (also DSP-2/3/4) cartridges, emulated at instruction level running its own
// firmware (program ROM 2048 x 24 bit + data ROM 1024 x 16 bit, e.g. dsp1b.rom).
//
// The SNES talks to it through two ports: DR (data, 8 or 16 bit) and SR (status, read only).
// The DSP is run on demand: before every access from the SNES, the mmu runs it for the instructions of the time elapsed
// since the previous access (runFor), so the results are ready after the same time as on the hardware.

class necdsp
{
private:

	unsigned int programROM[2048] = {};
	unsigned short int dataROM[1024] = {};
	unsigned short int dataRAM[256] = {};

	struct flags
	{
		bool ov0 = false, ov1 = false, z = false, c = false, s0 = false, s1 = false;
	};

	unsigned short int pc = 0;     // 11 bit
	unsigned short int rp = 0;     // 10 bit, data ROM pointer
	unsigned char dp = 0;          // data RAM pointer
	unsigned short int stack[4] = {};
	unsigned char sp = 0;
	short int k = 0, l = 0, m = 0, n = 0;
	unsigned short int a = 0, b = 0;
	flags flaga, flagb;
	unsigned short int tr = 0, trb = 0;
	unsigned short int sr = 0;     // status: RQM 15, USF1 14, USF0 13, DRS 12, DMA 11, DRC 10, SOC 9, SIC 8, EI 7, P1 1, P0 0
	unsigned short int dr = 0;
	unsigned short int si = 0, so = 0;

	static const unsigned short int RQM = 0x8000, DRS = 0x1000, DRC = 0x0400;

	void execOp(unsigned int opcode);
	void execJp(unsigned int opcode);
	void execLd(unsigned short int id, unsigned int dst);
	void execOne();
	double instructionsDue = 0.0;

public:

	bool loaded = false;

	// instructions per second of the DSP-1 (7.6MHz clock, one instruction per cycle)
	static constexpr double instructionsPerSecond = 7600000.0;

	// runs the DSP for that many instructions (fractions are kept for the next call)
	void runFor(double instructions);

	// firmware: 2048 program words (3 bytes, little endian) followed by 1024 data words (2 bytes, little endian)
	bool loadFirmware(const std::string& path, std::string& errorMsg);
	void reset();

	unsigned char readDR();
	void writeDR(unsigned char val);
	unsigned char readSR();

	void serialize(stateSerializer& s);
};

#endif
