/* mem mgmt unit */

#ifndef MMU_H
#define MMU_H

#include <iomanip>
#include <sstream>
#include <string>
#include <fstream>
#include <vector>
#include <algorithm>
#include <functional>
#include <memory>
#include <random>
#include "necdsp.h"
#include "superfx.h"
#include "sdd1.h"
#include "sa1.h"
#include "ppu.h"
#include "apu.h"
#include "cpu5a22.h"
#include "genericMMU.h"
#include "stateSerializer.h"

struct DMA 
{
public:
	bool enabled = false;
	bool repeat = false;
	bool terminated = false;
	bool doTransfer = false;

	unsigned char direction = 0;
	unsigned char addressing_mode = 0;
	unsigned char dma_mode = 0;
	unsigned int indirect_address = 0;
	unsigned char repCount = 0;
	unsigned int aaddress = 0;
	unsigned int address = 0;
	unsigned int size = 0;
	unsigned char indBank = 0;
	unsigned char bAdr = 0;
	unsigned char aBank = 0;
	unsigned char fromB = 0;

	DMA() {};
	void hdmaEnable(bool e) 
	{
		enabled = e;
	}
};

class mmu: public genericMMU
{
private:

	cpu5a22* pCPU = nullptr;
	ppu* pPPU;
	apu* pAPU;
	unsigned char* snesRAM;

	bool nmiFlag = false;
	bool nmiFlagReadEarly = false; // RDNMI read the flag set during the current instruction, before the PPU got there
	unsigned char nmiTimen = 0;

	bool vIrqEnabled = false;
	unsigned short int vIrqTimer = 0;

	bool hIrqEnabled = false;
	unsigned short int hIrqTimer = 0;

	bool irqTriggered = false;
	
	int isHiRom = false;
	bool hasSRAM = false;
	unsigned int sramSize = 0;
	// LoROM: SRAM in banks $70-$7D/$F0-$FF at $0000-$7FFF; with a ROM up to 2MB and SRAM up to 32KB the whole bank
	// mirrors it, otherwise $8000-$FFFF is ROM (e.g. Fire Emblem - Thracia 776, 4MB)
	bool loRomSramWholeBank = true;
	bool isLoRomSram(unsigned char bank, unsigned short int adr) const
	{
		return (((bank >= 0x70) && (bank < 0x7e)) || (bank >= 0xf0)) && ((adr < 0x8000) || loRomSramWholeBank);
	}
	std::string sramFileName = "";
	std::vector<unsigned char> sram;
	// HiROM: 8K of SRAM at $6000-$7FFF of each bank $20-$3F/$A0-$BF, consecutive banks map consecutive 8K blocks
	unsigned int hiRomSramOffset(unsigned char bank, unsigned short int adr) { return ((((unsigned int)bank & 0x1f) << 13) | (adr - 0x6000u)) % sramSize; }
	int standard = 0; // 0 NTSC, 1 PAL
	
	//unsigned short int input1latch = 0;
	unsigned char oldJoyWR = 0;
	bool latchLine = false;
	unsigned short int latchedState = 0;
	unsigned short int joypadSerialState() const;

	unsigned short int cgramAddress = 0;

	void DMAstart(unsigned char val);
	DMA HDMAS[8];
	void mmuDMATransfer(unsigned char dma_mode, unsigned char dma_dir, unsigned char dma_step,unsigned int& cpu_address, unsigned char io_address);
	void dma_transferByte(unsigned short int aAdr, unsigned char aBank, unsigned char bAdr, bool fromB);
	void hdmaLoadFromRegisters(int ch);
	void hdmaStoreToRegisters(int ch);
	//const int hdmaAmount = 128;

	unsigned char wram281x[3];

	bool isKeyDownPressed = false;
	bool isKeyUpPressed = false;
	bool isKeyLeftPressed = false;
	bool isKeyRightPressed = false;
	bool isKeyStartPressed = false;
	bool isKeySelectPressed = false;
	bool isKeyAPressed = false;
	bool isKeyBPressed = false;
	bool isKeyXPressed = false;
	bool isKeyYPressed = false;
	bool isKeyLPressed = false;
	bool isKeyRPressed = false;

	bool m_read_ophct = false;
	bool m_read_opvct = false;

	// H/V counter latch: WRIO (4201h) bit 7 going from 1 to 0, or a read of SLHV (2137h) while WRIO bit 7 is 1,
	// copies the counters to OPHCT/OPVCT (213Ch/213Dh) and sets STAT78 (213Fh) bit 6
	unsigned char wrio = 0xff;
	unsigned short int latchedH = 0;
	unsigned short int latchedV = 0;
	void latchCounters();

	// CPU timing: a CPU cycle is 6 master clocks, accesses to slow memory take 8 or 12 (see addAccessTime).
	// extraMasterClocks collects the clocks beyond 6 of the current instruction, and those of its DMA transfers
	bool fastRom = false; // MEMSEL (420Dh) bit 0: ROM at banks 80h-FFh accessed in 6 master clocks instead of 8
	int extraMasterClocks = 0;
	int accessCount = 0;      // memory accesses of the current instruction
	bool accessTiming = true; // off while a DMA moves the data: the DMA time is added as a whole
	void addAccessTime(unsigned int address);

	// suspends the access timing for a scope: the reads/writes of (H)DMA are not CPU accesses
	struct scopedNoAccessTiming
	{
		bool& flag;
		const bool saved;
		scopedNoAccessTiming(bool& f) : flag(f), saved(f) { flag = false; }
		~scopedNoAccessTiming() { flag = saved; }
	};

	// called before the CPU accesses the APU ports, with the master clocks elapsed in the current instruction:
	// the APU is brought to that moment, so the CPU and the SPC700 see each other's port writes in the right order
	std::function<void(int)> apuSync;
	// (the 6 clocks of the access are already counted: a write happens at their end, a read 4 clocks before it)
	void syncAPUPorts(unsigned int address, bool isRead)
	{
		if (!apuSync) return;
		const unsigned char bank = (unsigned char)(address >> 16);
		const unsigned short int adr = address & 0xffff;
		if (((bank & 0x40) == 0) && (adr >= 0x2140) && (adr < 0x2180)) apuSync(accessCount * 6 + extraMasterClocks - (isRead ? 4 : 0));
	}

	// DSP-1 coprocessor (necdsp), mapped according to the cartridge:
	// 1 LoROM up to 1MB: banks 30-3F/B0-BF 8000-FFFF, 2 bigger LoROM: banks 60-6F/E0-EF 0000-7FFF,
	// 3 HiROM: banks 00-1F/80-9F 6000-7FFF. DR in the lower half of the range, SR in the upper one
	std::unique_ptr<necdsp> dsp;
	int dspMapping = 0;
	long long dspLastClock = 0;
	std::function<long long()> masterClockNow; // set by frameRunner: the master clock of the current CPU access
	bool dspDecode(unsigned int address, bool& isSR);
	void dspCatchUp();

	// SuperFX: runs in parallel with the CPU, brought up to date at every CPU access to it and after every
	// CPU instruction (syncCoprocessors). Its RAM is the SRAM of the cartridge
	std::unique_ptr<superfx> gsu;
	long long gsuLastClock = 0;
	void gsuCatchUp();
	void gsuRunUntil(long long now);
	bool gsuRead(unsigned int address, unsigned char& val);
	bool gsuWrite(unsigned int address, unsigned char val);

	// S-DD1: maps the ROM (bank windows) and decompresses the data read by the DMA channels it arms
	std::unique_ptr<sdd1> sdd1Chip;
	bool sdd1Read(unsigned int address, unsigned char& val);
	bool sdd1Write(unsigned int address, unsigned char val);

	// SA-1: a second 65816 running in parallel, brought up to date at every CPU access to its registers, I-RAM and
	// BW-RAM, and after every CPU instruction (syncCoprocessors). Its BW-RAM is the SRAM
	std::unique_ptr<sa1> sa1Chip;
	void sa1CatchUp() { if (masterClockNow) sa1Chip->runUntil(masterClockNow()); }
	void sa1UpdateIRQ();

	// CPU data bus (MDR): last value read or written, returned when reading unmapped addresses
	unsigned char cpuOpenBus = 0;
	static bool isOpenBusAddress(unsigned short int adr);
	unsigned char readBus(unsigned int address);

public:

	mmu(ppu& thePPU,apu& theAPU);
	void powerOn();

	// power-on contents of WRAM and of a new SRAM: random bytes, as on the hardware (and Mesen's default); some
	// games depend on it (e.g. Death Brade, Super Keiba 2). Seed 0: a different one at every power on; the tests
	// set a fixed seed, so their results can be reproduced
	static inline unsigned int ramPowerOnSeed = 0;
	// zeros instead: some demos and cracks read RAM they never initialized (e.g. HBT&TRG.SMC, which starts DMAs from
	// NMI if $0424 isn't zero)
	static inline bool ramPowerOnZeros = false;
	void fillPowerOnRandom(unsigned char* data, size_t length);
	void saveSram();
	void setCPU(cpu5a22& theCPU) { pCPU = &theCPU; }
	void write8(unsigned int address, unsigned char val);
	unsigned char read8(unsigned int address);

	// master clocks of an instruction = 6 * its CPU cycles + the extra ones collected from startInstructionTiming()
	void startInstructionTiming() { extraMasterClocks = 0; accessCount = 0; }
	int getExtraMasterClocks() { return extraMasterClocks; }
	void setAPUSync(std::function<void(int)> sync) { apuSync = sync; }

	// DSP-1: firmware loaded by the romLoader, mapping 1-3 (see dspMapping)
	void attachDSP(std::unique_ptr<necdsp> theDSP, int mapping) { dsp = std::move(theDSP); dspMapping = mapping; dspLastClock = 0; }
	void setMasterClockSource(std::function<long long()> clockNow) { masterClockNow = clockNow; }

	// SuperFX: the cartridge RAM is the SRAM (hasSram must be called first, with a power of 2 size)
	void attachSuperFX(const std::vector<unsigned char>& romImage)
	{
		gsu = std::make_unique<superfx>();
		gsu->attach(romImage, sram.data(), sramSize);
		gsuLastClock = 0;
	}
	void attachSDD1(const std::vector<unsigned char>& romImage)
	{
		sdd1Chip = std::make_unique<sdd1>();
		sdd1Chip->attach(romImage);
	}
	void attachSA1(const std::vector<unsigned char>& romImage)
	{
		sa1Chip = std::make_unique<sa1>();
		sa1Chip->attach(romImage, sram.data(), sramSize, standard == 1);
	}
	// coprocessors running on their own (SuperFX, SA-1) catch up to the master clock "now"
	void syncCoprocessors(long long now)
	{
		if (gsu) gsuRunUntil(now);
		if (sa1Chip) { sa1Chip->runUntil(now); sa1UpdateIRQ(); }
	}
	// the master clock of the current access: the base plus the clocks elapsed in the current instruction
	int getElapsedInInstruction() { return accessCount * 6 + extraMasterClocks; }
	int getAccessCount() { return accessCount; } // memory accesses of the current instruction (diagnostics)
	unsigned char* getInternalRAMPtr() { return snesRAM; }
	void hasSram(std::string& sramName, unsigned int sz)
	{
		if (sz == 0) return;
		hasSRAM = true; sramFileName = sramName; sramSize = sz;
		sram.assign(sz, 0);
	}
	void loadSram(const std::vector<unsigned char>& data) { std::copy(data.begin(), data.begin() + (std::min)(data.size(), sram.size()), sram.begin()); }
	unsigned char get4200() { return nmiTimen; }

	bool isVIRQEnabled() { return vIrqEnabled; }
	unsigned short int getVIRQScanline() { return vIrqTimer; }

	bool isHIRQEnabled() 
	{ 
		return hIrqEnabled; 
	}
	unsigned short int getHIRQPos() 
	{ 
		return hIrqTimer; 
	}

	void setIrqTriggered() { irqTriggered = true; }
	bool isIrqTriggered() const { return irqTriggered; }

	// V-only timer IRQ condition (V=VTIME): when it becomes true by a write to NMITIMEN/VTIME
	// on the VTIME scanline, past H=0, the IRQ fires immediately (the PPU only checks it at H=0). The scanline is the one at
	// the moment of the write, not at the start of the instruction
	bool isVOnlyIRQConditionTrue() { return vIrqEnabled && !hIrqEnabled && (pPPU->getTimerIRQScanline(getElapsedInInstruction()) == (int)vIrqTimer); }
	void checkVIRQEnabledMidScanline(bool wasActive);

	void serialize(stateSerializer& s);

	void resetHDMA(bool midFrame);
	void executeHDMA();

	bool isVblankNMIEnabled() { return ((nmiTimen & 0x80) == 0x80); }
	// a RDNMI read in the instruction during which the vblank started has already taken (and cleared) the flag
	void setNMIFlag() { if (nmiFlagReadEarly) nmiFlagReadEarly = false; else nmiFlag = true; }
	// joypad auto read (at vblank start, if enabled in $4200): it clocks out all the bits of the serial port,
	// so manual reads of $4016 without a new latch return 1
	void autoJoypadRead() { if (nmiTimen & 0x01) latchedState = 0xffff; }
	void clearNMIFlag() { nmiFlag = false; nmiFlagReadEarly = false; }
	void setStandard(int val) { standard = val; pPPU->setStandard(val); if (sa1Chip) sa1Chip->setPal(val == 1); }
	void setHiRom(bool val) { isHiRom = val; }
	void setRomSize(size_t romBytes) { loRomSramWholeBank = (romBytes <= 0x200000) && (sramSize <= 0x8000); }

	void pressSelectKey(bool val) { isKeySelectPressed = val; }
	void pressStartKey(bool val) { isKeyStartPressed = val; }
	void pressRightKey(bool val) { isKeyRightPressed = val; }
	void pressLeftKey(bool val) { isKeyLeftPressed = val; }
	void pressUpKey(bool val) { isKeyUpPressed = val; }
	void pressDownKey(bool val) { isKeyDownPressed = val; }
	void pressAKey(bool val) { isKeyAPressed = val; }
	void pressBKey(bool val) { isKeyBPressed = val; }
	void pressXKey(bool val) { isKeyXPressed = val; }
	void pressYKey(bool val) { isKeyYPressed = val; }
	void pressLKey(bool val) { isKeyLPressed = val; }
	void pressRKey(bool val) { isKeyRPressed = val; }
	~mmu();
};

#endif
