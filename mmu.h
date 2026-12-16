/* mem mgmt unit */

#ifndef MMU_H
#define MMU_H

#include <iomanip>
#include <sstream>
#include <string>
#include <fstream>
#include <vector>
#include <algorithm>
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
	unsigned char nmiTimen = 0;

	bool vIrqEnabled = false;
	unsigned short int vIrqTimer = 0;

	bool hIrqEnabled = false;
	unsigned short int hIrqTimer = 0;

	bool irqTriggered = false;
	
	int isHiRom = false;
	bool hasSRAM = false;
	unsigned int sramSize = 0;
	std::string sramFileName = "";
	std::vector<unsigned char> sram;
	// HiROM: 8K of SRAM at $6000-$7FFF of each bank $20-$3F/$A0-$BF, consecutive banks map consecutive 8K blocks
	unsigned int hiRomSramOffset(unsigned char bank, unsigned short int adr) { return ((((unsigned int)bank & 0x1f) << 13) | (adr - 0x6000u)) % sramSize; }
	int standard = 0; // 0 NTSC, 1 PAL
	
	//unsigned short int input1latch = 0;
	unsigned char oldJoyWR = 0;
	bool latchLine = false;
	unsigned short int latchedState = 0;

	unsigned short int cgramAddress = 0;

	void DMAstart(unsigned char val);
	DMA HDMAS[8];
	void mmuDMATransfer(unsigned char dma_mode, unsigned char dma_dir, unsigned char dma_step,unsigned int& cpu_address, unsigned char io_address);
	void dma_transferByte(unsigned short int aAdr, unsigned char aBank, unsigned char bAdr, bool fromB);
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

	// CPU data bus (MDR): last value read or written, returned when reading unmapped addresses
	unsigned char cpuOpenBus = 0;
	static bool isOpenBusAddress(unsigned short int adr);
	unsigned char readBus(unsigned int address);

public:

	mmu(ppu& thePPU,apu& theAPU);
	void powerOn();
	void saveSram();
	void setCPU(cpu5a22& theCPU) { pCPU = &theCPU; }
	void write8(unsigned int address, unsigned char val);
	unsigned char read8(unsigned int address);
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

	void serialize(stateSerializer& s);

	void resetHDMA(bool midFrame);
	void executeHDMA();

	bool isVblankNMIEnabled() { return ((nmiTimen & 0x80) == 0x80); }
	void setNMIFlag() { nmiFlag = true; }
	// joypad auto read (at vblank start, if enabled in $4200): it clocks out all the bits of the serial port,
	// so manual reads of $4016 without a new latch return 1
	void autoJoypadRead() { if (nmiTimen & 0x01) latchedState = 0xffff; }
	void clearNMIFlag() { nmiFlag = false; }
	void setStandard(int val) { standard = val; pPPU->setStandard(val); }
	void setHiRom(bool val) { isHiRom = val; }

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
