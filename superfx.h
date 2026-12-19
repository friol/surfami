
#ifndef SUPERFX_H
#define SUPERFX_H

#include <vector>
#include "stateSerializer.h"

// SuperFX (GSU-1/GSU-2): the RISC coprocessor of Star Fox, Yoshi's Island, Doom etc., emulated at instruction level.
//
// The GSU runs in parallel with the CPU, from the cartridge ROM/RAM or its 512 byte instruction cache, and draws
// bitmaps into the cartridge RAM (PLOT) that the CPU then DMAs to VRAM. It is run on demand like the DSP-1: the mmu
// runs it for the master clocks elapsed before every access of the CPU to it, and after every CPU instruction, so the
// IRQ raised by STOP reaches the CPU in time. Timing as in bsnes: 1 master clock per cycle at 21MHz (CLSR=1),
// 2 at 10.7MHz, 5/6 per ROM/RAM access.
//
// Cartridge map, CPU side: 00-3F/80-BF:3000-34FF GSU registers and cache, 6000-7FFF first 8K of the RAM,
// 8000-FFFF ROM (LoROM); 40-5F/C0-DF ROM (64K banks); 70-71/F0-F1 RAM.
// GSU side: 00-3F ROM (LoROM), 40-5F ROM (64K banks), 70-71 RAM.

class superfx
{
private:

	std::vector<unsigned char> rom;
	unsigned char* ram = nullptr; // the cartridge RAM (battery backed: it is the mmu SRAM)
	unsigned int ramMask = 0;

	struct pixelCache
	{
		unsigned short int offset = 0xffff;
		unsigned char bitpend = 0;
		unsigned char data[8] = {};
	};

	// everything that changes while running, in one block for the save states
	struct gsuState
	{
		unsigned short int r[16] = {};
		bool r14Modified = false, r15Modified = false;

		// SFR flags
		bool z = false, cy = false, s = false, ov = false, g = false, rflag = false;
		bool alt1 = false, alt2 = false, il = false, ih = false, b = false, irq = false;

		unsigned char pbr = 0, rombr = 0, rambr = 0, bramr = 0;
		unsigned char cfgr = 0, scbr = 0, clsr = 0, scmr = 0, por = 0, colr = 0;
		unsigned short int cbr = 0;
		unsigned char sreg = 0, dreg = 0;
		unsigned char pipeline = 0x01;

		// ROM buffer (GETB/GETC read the byte at ROMBR:R14, fetched after a write to R14)
		unsigned char romdr = 0;
		int romcl = 0;
		// RAM buffer (stores are written after a delay)
		unsigned short int ramar = 0;
		unsigned char ramdr = 0;
		int ramcl = 0;
		unsigned short int ramaddr = 0; // last RAM address (SBK)

		unsigned char cache[512] = {};
		bool cacheValid[32] = {};
		pixelCache pixel[2];

		long long budget = 0; // master clocks the GSU can still run for
	} st;

	static const unsigned char vcr = 4; // version: GSU-2

	// register access: R14 refreshes the ROM buffer, a write to R15 is a jump
	void setR(int n, unsigned short int v)
	{
		st.r[n] = v;
		if (n == 14) st.r14Modified = true;
		else if (n == 15) st.r15Modified = true;
	}
	unsigned short int sr() const { return st.r[st.sreg]; }
	void dr(unsigned short int v) { setR(st.dreg, v); }
	void resetPrefix() { st.b = st.alt1 = st.alt2 = false; st.sreg = st.dreg = 0; }
	void setSZ(unsigned short int v) { st.s = (v & 0x8000) != 0; st.z = (v == 0); }
	int accessCycles() const { return st.clsr ? 5 : 6; }

	void step(int clocks);
	unsigned char busRead(unsigned int addr);
	void busWrite(unsigned int addr, unsigned char val);

	void syncROMBuffer() { if (st.romcl) step(st.romcl); }
	void updateROMBuffer() { st.rflag = true; st.romcl = accessCycles(); }
	unsigned char readROMBuffer() { syncROMBuffer(); return st.romdr; }
	void syncRAMBuffer() { if (st.ramcl) step(st.ramcl); }
	unsigned char readRAMBuffer(unsigned short int addr) { syncRAMBuffer(); return busRead(0x700000 + (st.rambr << 16) + addr); }
	void writeRAMBuffer(unsigned short int addr, unsigned char val) { syncRAMBuffer(); st.ramcl = accessCycles(); st.ramar = addr; st.ramdr = val; }

	unsigned char readOpcode(unsigned short int addr);
	unsigned char peekpipe();
	unsigned char pipe();
	void flushCache() { for (auto& v : st.cacheValid) v = false; }

	unsigned char color(unsigned char source) const;
	void plot(unsigned char x, unsigned char y);
	unsigned char rpix(unsigned char x, unsigned char y);
	unsigned int pixelAddress(unsigned char x, unsigned char y, unsigned int& bpp) const;
	void flushPixelCache(pixelCache& cache);

	void execOne();
	void instruction(unsigned char op);

public:

	// rom: the whole ROM image; ram: the cartridge RAM, ramSize a power of 2
	void attach(const std::vector<unsigned char>& romImage, unsigned char* ramPtr, unsigned int ramSize);
	void reset();

	// runs the GSU for that many master clocks (nothing if it is stopped)
	void runFor(long long masterClocks);
	bool isRunning() const { return st.g; }

	// the IRQ line to the CPU: raised by STOP (unless masked in CFGR), lowered by reading SFR high byte
	bool irqLine() const { return st.irq; }

	// CPU side
	unsigned char readIO(unsigned short int adr);
	void writeIO(unsigned short int adr, unsigned char val);
	// ROM seen by the CPU (offset in the ROM image): while the GSU runs from ROM, the CPU reads interrupt vectors
	// pointing to WRAM (the games keep their NMI/IRQ handlers there)
	unsigned char cpuReadROM(unsigned int romOffset);
	bool cpuOwnsRAM() const { return !(st.g && (st.scmr & 0x08)); }
	unsigned int getRamMask() const { return ramMask; }
	unsigned char* getRam() { return ram; }

	void serialize(stateSerializer& s);
};

#endif
