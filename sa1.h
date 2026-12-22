/* SA-1 - 65C816 coprocessor at 10.74MHz (Super Mario RPG, Kirby's Dream Land 3, Kirby Super Star...) */

#ifndef SA1_H
#define SA1_H

#include <vector>
#include <memory>
#include "genericMMU.h"
#include "stateSerializer.h"

class cpu5a22;

/*
	The SA-1 is a second 65C816 (4 times faster than the SNES CPU: one cycle every 2 master clocks) with:
	- 2K of I-RAM shared with the SNES CPU, the BW-RAM (the battery backed RAM of the cartridge, also readable as a
	  2/4 bit per pixel bitmap) and the ROM, mapped in 1MB blocks (Super MMC)
	- messages and interrupts between the two CPUs, its own vectors and the SNES CPU NMI/IRQ vectors replaceable
	- arithmetic unit (multiplication, division, cumulative sum), variable length bit reads, H/V timer
	- DMA between ROM, BW-RAM and I-RAM, and the character conversion DMA: bitmaps to SNES tiles

	SNES CPU side:                                    SA-1 side:
	00-3F/80-BF:2200-23FF  registers                  00-3F/80-BF:0000-07FF  I-RAM
	00-3F/80-BF:3000-37FF  I-RAM                      00-3F/80-BF:2200-23FF  registers
	00-3F/80-BF:6000-7FFF  BW-RAM 8K block (BMAPS)    00-3F/80-BF:3000-37FF  I-RAM
	00-3F/80-BF:8000-FFFF  ROM, LoROM (CXB-FXB)       00-3F/80-BF:6000-7FFF  BW-RAM 8K block (BMAP), or bitmap
	40-4F:0000-FFFF        BW-RAM                     00-3F/80-BF:8000-FFFF  ROM, LoROM (CXB-FXB)
	C0-FF:0000-FFFF        ROM, HiROM (CXB-FXB)       40-4F:0000-FFFF        BW-RAM
	                                                  60-6F:0000-FFFF        BW-RAM as bitmap (BBF)
	                                                  C0-FF:0000-FFFF        ROM, HiROM (CXB-FXB)

	The SA-1 runs in parallel with the SNES CPU: it is brought up to the master clock of every SNES CPU access to the
	cartridge, and after every SNES CPU instruction (runUntil)
*/
class sa1 : public genericMMU
{
public:
	sa1();
	~sa1();

	// the BW-RAM is the SRAM of the cartridge (owned by the mmu)
	void attach(const std::vector<unsigned char>& romImage, unsigned char* bwramData, unsigned int bwramBytes, bool isPal);
	// the region is known after the ROM is attached (and can be forced in the settings): lines per frame of the timer
	void setPal(bool isPal) { pal = isPal; }

	// runs the SA-1 up to the master clock "now"
	void runUntil(long long now);

	// SNES CPU accesses: false if the address is not mapped by the cartridge (WRAM, PPU, etc.)
	bool cpuRead(unsigned int address, unsigned char openBus, unsigned char& val);
	bool cpuWrite(unsigned int address, unsigned char val);
	// does a SNES CPU access to the address need the SA-1 to be up to date (registers, I-RAM, BW-RAM)?
	static bool isSharedAddress(unsigned int address);

	// IRQ line to the SNES CPU (messages from the SA-1, character conversion DMA)
	bool snesIrqLine() const { return (sfrIrq && sieIrq) || (sfrChdma && sieChdma); }

	void serialize(stateSerializer& s);

	// SA-1 CPU bus
	void write8(unsigned int address, unsigned char val) override;
	unsigned char read8(unsigned int address) override;

private:
	std::unique_ptr<cpu5a22> core;
	long long clock = 0;		// master clocks the SA-1 has run for
	int extraClocks = 0;		// clocks beyond 2 per cycle of the current SA-1 instruction (BW-RAM accesses)
	bool coreStopped = false;	// unknown opcode: the SA-1 stops
	bool fetchingResetVector = false;

	std::vector<unsigned char> rom;
	unsigned char* bwram = nullptr;
	unsigned int bwramSize = 0;
	unsigned char iram[0x800] = {};
	bool pal = false;
	unsigned char sa1OpenBus = 0;

	// memory
	unsigned int romOffset(unsigned int address) const;	// address in 00-3F/80-BF:8000-FFFF or C0-FF
	unsigned char romRead(unsigned int address) const;
	unsigned char bwramRead(unsigned int offset) const { return bwramSize ? bwram[offset % bwramSize] : 0; }
	void bwramWrite(unsigned int offset, unsigned char val) { if (bwramSize) bwram[offset % bwramSize] = val; }
	unsigned char bitmapRead(unsigned int offset) const;
	void bitmapWrite(unsigned int offset, unsigned char val);
	// the protected area (BWPA) is written only if one of the two CPUs has enabled the writes (SBWE/CBWE)
	bool bwramWritable(unsigned int offset) const { return sbwe || cbwe || ((offset % (bwramSize ? bwramSize : 1)) >= (256u << bwpa)); }
	unsigned char peek(unsigned int address) const; // SA-1 side read without side effects (variable length bit reads)

	// registers
	unsigned char readRegisterSNES(unsigned short int adr, unsigned char openBus);
	void writeRegisterSNES(unsigned short int adr, unsigned char val);
	unsigned char readRegisterSA1(unsigned short int adr);
	void writeRegisterSA1(unsigned short int adr, unsigned char val);
	void writeSharedDMARegister(unsigned short int adr, unsigned char val);
	void updateSA1Irq();

	// CCNT (2200h): SA-1 control from the SNES CPU
	bool resb = true;			// SA-1 held in reset
	bool rdyb = false;			// SA-1 waiting
	unsigned char smeg = 0;		// message SNES -> SA-1
	// SIE/SIC/SFR: interrupts to the SNES CPU
	bool sieIrq = false, sieChdma = false;
	bool sfrIrq = false, sfrChdma = false;
	bool snesIvsw = false, snesNvsw = false;	// SNES IRQ/NMI vectors from SIV/SNV
	unsigned char cmeg = 0;		// message SA-1 -> SNES
	unsigned short int crv = 0, cnv = 0, civ = 0;	// SA-1 reset, NMI, IRQ vectors
	unsigned short int snv = 0, siv = 0;			// SNES NMI, IRQ vectors
	// CIE/CIC/CFR: interrupts to the SA-1
	bool cieIrq = false, cieTimer = false, cieDma = false, cieNmi = false;
	bool cfrIrq = false, cfrTimer = false, cfrDma = false, cfrNmi = false;

	// Super MMC: 1MB ROM blocks of 00-1F/C0-CF, 20-3F/D0-DF, 80-9F/E0-EF, A0-BF/F0-FF (bit 7: also for the LoROM banks)
	unsigned char mmcBank[4] = { 0, 1, 2, 3 };
	unsigned char bmaps = 0;	// SNES BW-RAM block at 6000-7FFF
	unsigned char bmap = 0;		// SA-1 BW-RAM block at 6000-7FFF (bit 7: bitmap)
	bool sbwe = false, cbwe = false;	// BW-RAM write enable (SNES, SA-1)
	unsigned char bwpa = 0x0f;	// BW-RAM write protected area: 256 << bwpa bytes
	unsigned char siwp = 0, ciwp = 0;	// I-RAM write enable, 256 bytes pages (SNES, SA-1)
	bool bitmap2bpp = false;	// BBF: bitmap BW-RAM 2 bits per pixel (else 4)

	// H/V timer (counters in master clocks for H)
	bool timerLinear = false, timerHEn = false, timerVEn = false;
	unsigned short int hcnt = 0, vcnt = 0;
	int timerH = 0, timerV = 0;
	unsigned short int hcr = 0, vcr = 0;
	void advanceTimer(int masterClocks);

	// arithmetic
	bool mathDivide = false, mathCumulative = false;
	unsigned short int ma = 0, mb = 0;
	unsigned long long mr = 0;
	bool mathOverflow = false;

	// variable length bit reads
	bool vbAutoIncrement = false;
	unsigned char vbLength = 16;
	unsigned int vda = 0;
	unsigned char vbit = 0;
	unsigned int variableBits() const;

	// DMA
	bool dmaEnable = false, dmaCharConv = false, dmaCharConvType1 = false, dmaDestBwram = false;
	unsigned char dmaSource = 0;	// 0 ROM, 1 BW-RAM, 2 I-RAM
	unsigned char cdmaDepth = 0;	// character conversion: 0 8bpp, 1 4bpp, 2 2bpp
	unsigned char cdmaWidth = 0;	// characters per line of the virtual VRAM: 1 << cdmaWidth
	unsigned int sda = 0, dda = 0;
	unsigned short int dtc = 0;
	unsigned char brf[16] = {};
	int cc2Line = 0;
	bool cc1Active = false;			// type 1 character conversion: SNES DMA reads of BW-RAM get tiles
	void dmaNormal();
	void dmaCC2();
	unsigned char dmaCC1Read(unsigned int bwramOffset);
};

#endif
