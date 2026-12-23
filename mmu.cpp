
/* surFami emu - BUS, DMAs, etc. */

#include "mmu.h"
#include "logger.h"

extern logger glbTheLogger;

//

mmu::mmu(ppu& thePPU,apu& theAPU)
{
	pPPU = &thePPU;
	pAPU = &theAPU;
	snesRAM = new unsigned char[0x1000000];
	powerOn();
}

void mmu::fillPowerOnRandom(unsigned char* data, size_t length)
{
	if (ramPowerOnZeros) { memset(data, 0, length); return; }

	static std::mt19937 generator(ramPowerOnSeed ? ramPowerOnSeed : std::random_device{}());
	static unsigned int generatorSeed = ramPowerOnSeed;
	if (ramPowerOnSeed && (ramPowerOnSeed != generatorSeed))
	{
		generator.seed(ramPowerOnSeed);
		generatorSeed = ramPowerOnSeed;
	}
	for (size_t i = 0; i < length; i++) data[i] = (unsigned char)(generator() & 0xff);
}

// state at power on: memory (ROM and SRAM included) and registers cleared, no ROM loaded
void mmu::powerOn()
{
	memset(snesRAM, 0, 0x1000000);
	fillPowerOnRandom(snesRAM + 0x7e0000, 0x20000);
	// the DMA registers are $FF at power on: a channel enabled without being set up transfers from the B bus $21FF
	// to the A bus (no effect). E.g. hello.sfc enables HDMA channel 2 without setting it: with zeros it would write
	// WRAM bytes to $2100 (INIDISP), blanking part of the picture
	memset(snesRAM + 0x4300, 0xff, 0x80);

	nmiFlag = false;
	nmiFlagReadEarly = false;
	nmiTimen = 0;
	vIrqEnabled = false;
	vIrqTimer = 0;
	hIrqEnabled = false;
	hIrqTimer = 0;
	irqTriggered = false;

	isHiRom = false;
	hasSRAM = false;
	loRomSramWholeBank = true;
	sramSize = 0;
	sramFileName = "";
	sram.clear();
	standard = 0;

	oldJoyWR = 0;
	latchLine = false;
	latchedState = 0;
	isKeyDownPressed = isKeyUpPressed = isKeyLeftPressed = isKeyRightPressed = false;
	isKeyStartPressed = isKeySelectPressed = false;
	isKeyAPressed = isKeyBPressed = isKeyXPressed = isKeyYPressed = isKeyLPressed = isKeyRPressed = false;

	cgramAddress = 0;
	for (int i = 0; i < 8; i++)
	{
		HDMAS[i] = DMA();
	}
	memset(wram281x, 0, sizeof(wram281x));
	m_read_ophct = false;
	m_read_opvct = false;
	wrio = 0xff;
	latchedH = 0;
	latchedV = 0;
	cpuOpenBus = 0;
	fastRom = false;
	extraMasterClocks = 0;
	accessTiming = true;

	// the romLoader attaches the coprocessor of the new cartridge, if any
	dsp.reset();
	dspMapping = 0;
	dspLastClock = 0;
	gsu.reset();
	sdd1Chip.reset();
	sa1Chip.reset();
	gsuLastClock = 0;
	if (pCPU) pCPU->setCartridgeIRQ(false);
}

// the SA-1 IRQ line to the CPU: messages from the SA-1, character conversion DMA
void mmu::sa1UpdateIRQ()
{
	if (pCPU) pCPU->setCartridgeIRQ(sa1Chip->snesIrqLine());
}

void mmu::serialize(stateSerializer& s)
{
	// I/O registers kept in bank 0 (DMA channels, CPU math, etc.) and WRAM; ROM is not saved
	s.ioBytes(snesRAM, 0x8000);
	s.ioBytes(snesRAM + 0x7e0000, 0x20000);

	if (hasSRAM) s.ioBytes(sram.data(), sram.size());

	s.io(nmiFlag);
	s.io(nmiFlagReadEarly);
	s.io(nmiTimen);
	s.io(vIrqEnabled);
	s.io(vIrqTimer);
	s.io(hIrqEnabled);
	s.io(hIrqTimer);
	s.io(irqTriggered);

	s.io(oldJoyWR);
	s.io(latchLine);
	s.io(latchedState);

	s.io(cgramAddress);
	s.io(HDMAS);
	s.io(wram281x);
	s.io(m_read_ophct);
	s.io(m_read_opvct);
	s.io(wrio);
	s.io(latchedH);
	s.io(latchedV);
	s.io(cpuOpenBus);
	s.io(fastRom);

	// the same ROM is loaded when a state is restored, so the DSP is there in both cases
	if (dsp) dsp->serialize(s);
	if (sdd1Chip) sdd1Chip->serialize(s);
	if (sa1Chip)
	{
		sa1Chip->serialize(s);
		sa1UpdateIRQ();
	}
	if (gsu)
	{
		gsu->serialize(s);
		if (pCPU) pCPU->setCartridgeIRQ(gsu->irqLine());
	}
}

// copies the H/V counters, at the time of the current access, to OPHCT/OPVCT.
// The PPU is advanced after every instruction: the accesses of the current one so far are added to its position
void mmu::latchCounters()
{
	const int lineClocks = (int)pPPU->lineMasterClocks();
	int clocks = pPPU->getHClock() + accessCount * 6 + extraMasterClocks;
	int v = pPPU->getCurrentScanline();
	if (clocks >= lineClocks) { clocks -= lineClocks; v++; }
	latchedH = (unsigned short int)(clocks / 4);	// a dot is 4 master clocks
	latchedV = (unsigned short int)v;
	pPPU->m_stat78 |= 0x40;
}

// master clocks of a CPU access beyond the 6 of a fast cycle:
// banks 00-3F/80-BF: 0000-1FFF WRAM 8, 2000-3FFF 6, 4000-41FF (joypads) 12, 4200-5FFF 6, 6000-7FFF 8,
// 8000-FFFF ROM 8 (6 in banks 80-BF with FastROM); banks 40-7F 8; banks C0-FF ROM 8 (6 with FastROM)
void mmu::addAccessTime(unsigned int address)
{
	if (!accessTiming) return;
	accessCount++;

	const unsigned char bank = (unsigned char)(address >> 16);
	const unsigned short int adr = address & 0xffff;

	if ((bank & 0x40) == 0)
	{
		if (adr < 0x2000) extraMasterClocks += 2;
		else if (adr < 0x4000) {}
		else if (adr < 0x4200) extraMasterClocks += 6;
		else if (adr < 0x6000) {}
		else if (adr < 0x8000) extraMasterClocks += 2;
		else if (!((bank & 0x80) && fastRom)) extraMasterClocks += 2;
	}
	else if (!((bank & 0x80) && fastRom))
	{
		extraMasterClocks += 2;
	}
}

// is the address a DSP-1 port? isSR tells SR (status) from DR (data)
bool mmu::dspDecode(unsigned int address, bool& isSR)
{
	if (!dsp) return false;
	const unsigned char bank = (unsigned char)((address >> 16) & 0x7f);
	const unsigned short int adr = address & 0xffff;

	switch (dspMapping)
	{
		case 1: if ((bank >= 0x30) && (bank <= 0x3f) && (adr >= 0x8000)) { isSR = (adr & 0x4000) != 0; return true; } break;
		case 2: if ((bank >= 0x60) && (bank <= 0x6f) && (adr < 0x8000)) { isSR = (adr & 0x4000) != 0; return true; } break;
		case 3: if ((bank <= 0x1f) && (adr >= 0x6000) && (adr < 0x8000)) { isSR = (adr & 0x1000) != 0; return true; } break;
	}
	return false;
}

// runs the DSP for the time elapsed since the CPU last accessed it
void mmu::dspCatchUp()
{
	// outside of frameRunner (debugger single steps) the time isn't known: a short run
	const long long now = masterClockNow ? masterClockNow() : dspLastClock + 1000;
	if (now > dspLastClock) dsp->runFor((now - dspLastClock) * necdsp::instructionsPerSecond / audioSystem::masterClock);
	dspLastClock = now;
}

// runs the SuperFX up to the master clock "now"; its IRQ line goes to the CPU
void mmu::gsuRunUntil(long long now)
{
	if (now > gsuLastClock) gsu->runFor(now - gsuLastClock);
	gsuLastClock = now;
	if (pCPU) pCPU->setCartridgeIRQ(gsu->irqLine());
}

void mmu::gsuCatchUp()
{
	// outside of frameRunner (debugger single steps) the time isn't known: a short run
	gsuRunUntil(masterClockNow ? masterClockNow() : gsuLastClock + 1000);
}

// SuperFX cartridge, CPU side: 00-3F/80-BF:3000-34FF GSU, 6000-7FFF first 8K of RAM, 8000-FFFF ROM (LoROM);
// 40-5F/C0-DF ROM (64K banks); 70-71/F0-F1 RAM. While the GSU runs, ROM (and RAM, if it owns it) is not
// accessible to the CPU: it is brought up to date before, to know whether it stopped
bool mmu::gsuRead(unsigned int address, unsigned char& val)
{
	if (!gsu) return false;
	const unsigned char bank = (unsigned char)((address >> 16) & 0x7f);
	const unsigned short int adr = address & 0xffff;

	if (bank < 0x40)
	{
		if ((adr >= 0x3000) && (adr < 0x3500))
		{
			gsuCatchUp();
			val = gsu->readIO(adr);
			if (pCPU) pCPU->setCartridgeIRQ(gsu->irqLine());
			return true;
		}
		if ((adr >= 0x6000) && (adr < 0x8000))
		{
			if (gsu->isRunning()) gsuCatchUp();
			val = gsu->cpuOwnsRAM() ? gsu->getRam()[adr & 0x1fff & gsu->getRamMask()] : cpuOpenBus;
			return true;
		}
		if (adr >= 0x8000)
		{
			if (gsu->isRunning()) gsuCatchUp();
			val = gsu->cpuReadROM(((bank & 0x3f) << 15) | (adr & 0x7fff));
			return true;
		}
		return false;
	}
	if (bank < 0x60)
	{
		if (gsu->isRunning()) gsuCatchUp();
		val = gsu->cpuReadROM(((bank & 0x1f) << 16) | adr);
		return true;
	}
	if ((bank == 0x70) || (bank == 0x71))
	{
		if (gsu->isRunning()) gsuCatchUp();
		val = gsu->cpuOwnsRAM() ? gsu->getRam()[(((bank & 1) << 16) | adr) & gsu->getRamMask()] : cpuOpenBus;
		return true;
	}
	return false;
}

bool mmu::gsuWrite(unsigned int address, unsigned char val)
{
	if (!gsu) return false;
	const unsigned char bank = (unsigned char)((address >> 16) & 0x7f);
	const unsigned short int adr = address & 0xffff;

	if (bank < 0x40)
	{
		if ((adr >= 0x3000) && (adr < 0x3500))
		{
			gsuCatchUp();
			gsu->writeIO(adr, val);
			if (pCPU) pCPU->setCartridgeIRQ(gsu->irqLine());
			return true;
		}
		if ((adr >= 0x6000) && (adr < 0x8000))
		{
			if (gsu->isRunning()) gsuCatchUp();
			gsu->getRam()[adr & 0x1fff & gsu->getRamMask()] = val;
			return true;
		}
		return adr >= 0x8000; // ROM
	}
	if (bank < 0x60) return true; // ROM
	if ((bank == 0x70) || (bank == 0x71))
	{
		if (gsu->isRunning()) gsuCatchUp();
		gsu->getRam()[(((bank & 1) << 16) | adr) & gsu->getRamMask()] = val;
		return true;
	}
	return false;
}

// S-DD1 cartridge, CPU side: 00-3F/80-BF:4800-4807 registers, 00-3F/80-BF:8000-FFFF and C0-FF ROM
bool mmu::sdd1Read(unsigned int address, unsigned char& val)
{
	if (!sdd1Chip) return false;
	const unsigned char bank = (unsigned char)(address >> 16);
	const unsigned short int adr = address & 0xffff;

	if ((bank & 0x40) == 0)
	{
		if (sdd1Chip->isRegister(adr))
		{
			val = sdd1Chip->readRegister(adr);
			return true;
		}
		if (adr >= 0x8000)
		{
			val = sdd1Chip->read(address);
			return true;
		}
		return false;
	}
	if (bank >= 0xc0)
	{
		val = sdd1Chip->read(address);
		return true;
	}
	return false;
}

// registers 4800h-4807h; the DMA source address and size registers (43x2h-43x6h) are watched, then written as usual
bool mmu::sdd1Write(unsigned int address, unsigned char val)
{
	if (!sdd1Chip) return false;
	const unsigned char bank = (unsigned char)(address >> 16);
	const unsigned short int adr = address & 0xffff;
	if (bank & 0x40) return bank >= 0xc0; // ROM

	if (sdd1Chip->isRegister(adr))
	{
		sdd1Chip->writeRegister(adr, val);
		return true;
	}
	if ((adr >= 0x4300) && (adr < 0x4380) && ((adr & 0x0f) >= 2) && ((adr & 0x0f) <= 6)) sdd1Chip->watchDMARegister(adr, val);
	return adr >= 0x8000; // ROM
}

void mmu::checkVIRQEnabledMidScanline(bool wasActive)
{
	if (!wasActive && isVOnlyIRQConditionTrue())
	{
		irqTriggered = true;
		// counted from the start of the instruction, which the PPU has not run yet
		pPPU->startTimerIRQ(getElapsedInInstruction() + 4 + ppu::timerIRQToCPU);
	}
}

void mmu::DMAstart(unsigned char val)
{
	// DMA start - bit set indicates which of the 8 DMA channels to start
	unsigned char dmaMask = val;

	std::stringstream strr;
	strr << std::hex << std::setw(2) << std::setfill('0') << (int)dmaMask;
	std::string sDMAmask = strr.str();

	//glbTheLogger.logMsg("DMA start called. DMA channels:"+sDMAmask);

	if (dmaMask == 0) return; // nothing to do, I hope

	// the CPU is halted during the DMA: 8 master clocks per byte, 8 per channel, about 16 to start/end it.
	// The bytes are moved with read8/write8, whose access time must not be counted
	accessTiming = false;
	extraMasterClocks += 16;

	// the DMA starts after the CPU has fetched the opcode that follows the write to 420B: that byte is on the data bus, and it
	// is what a DMA from an unmapped address copies (SNES3D Demo: the end of its mode 7 map). During the write PC still points
	// to the store instruction
	if (pCPU)
	{
		const unsigned int pb = pCPU->getPB() << 16;
		const unsigned int pc = pCPU->getPC();
		const unsigned char mode = read8(pb | pc) & 0x0f;
		const unsigned int length = (mode == 0x0f) ? 4 : (((mode >= 0x0c) || (mode == 0x09)) ? 3 : 2);
		read8(pb | ((pc + length) & 0xffff));	// leaves the byte in cpuOpenBus
	}

	for (int dmaChannel = 0;dmaChannel < 8;dmaChannel++)
	{
		if ((dmaMask & (1 << dmaChannel)) == (1 << dmaChannel))
		{
			extraMasterClocks += 8;
			unsigned char BBusAddr = snesRAM[0x4301 + (dmaChannel * 0x10)];
			unsigned char DMAConfig = snesRAM[0x4300 + (dmaChannel * 0x10)];
			unsigned char dma_dir = DMAConfig >> 7;             //  0 - write to BBus, 1 - read from BBus
			unsigned char dma_step = (DMAConfig >> 3) & 0b11;       //  0 - increment, 2 - decrement, 1/3 = none
			unsigned char dma_mode = (DMAConfig & 0b111);

			unsigned char hiBank = snesRAM[0x4304 + (dmaChannel * 0x10)];
			unsigned char hiAddr = snesRAM[0x4303 + (dmaChannel * 0x10)];
			unsigned char loAddr = snesRAM[0x4302 + (dmaChannel * 0x10)];

			unsigned int targetAddr = (hiBank << 16) | (hiAddr << 8) | loAddr;
			unsigned int byteCount = (snesRAM[0x4306 + (dmaChannel * 0x10)] << 8) | snesRAM[0x4305 + (dmaChannel * 0x10)];

			if (byteCount == 0)
			{
				byteCount = 0x10000;
			}

			std::stringstream strstrdgb;
			strstrdgb << std::hex << std::setw(4) << std::setfill('0') << (int)targetAddr;
			std::string sDMATargetAddr = strstrdgb.str();
			std::stringstream strstrdgb2;
			strstrdgb2 << std::hex << std::setw(4) << std::setfill('0') << (int)(0x2100 + BBusAddr);
			std::string sDMATargetAddr2 = strstrdgb2.str();

			//glbTheLogger.logMsg("DMA chan:" + std::to_string(dmaChannel)+ " DMA mode:"+std::to_string(dma_mode)+" DMA direction:"+std::to_string(dma_dir));

			if (dma_dir == 0)
			{
				//glbTheLogger.logMsg("Data will be written to:" + sDMATargetAddr2 + " DMA bytes to move:" + std::to_string(byteCount)+ " DMA mode: "+std::to_string(dma_mode));
			}
			else
			{
				//glbTheLogger.logMsg("DMA will be written to:" + sDMATargetAddr + " DMA bytes to move:" + std::to_string(byteCount) + " DMA mode: " + std::to_string(dma_mode));
			}

			// B-bus register offsets for each transfer unit, per DMA mode (modes 5/6/7 mirror 1/2/3)
			static const int bAdrOffsets[8][4] = {
				{0, 0, 0, 0},
				{0, 1, 0, 1},
				{0, 0, 0, 0},
				{0, 0, 1, 1},
				{0, 1, 2, 3},
				{0, 1, 0, 1},
				{0, 0, 0, 0},
				{0, 0, 1, 1}
			};

			// the A-bus address is stepped after every byte and wraps inside its bank
			const int aStep = (dma_step == 0) ? 1 : ((dma_step == 2) ? -1 : 0);
			unsigned short int aAdr = (unsigned short int)(targetAddr & 0xffff);
			unsigned int unitPos = 0;

			extraMasterClocks += 8 * byteCount;

			while (byteCount > 0)
			{
				dma_transferByte(aAdr, hiBank, (unsigned char)(BBusAddr + bAdrOffsets[dma_mode][unitPos & 3]), dma_dir != 0);
				aAdr = (unsigned short int)(aAdr + aStep);
				unitPos++;
				byteCount--;
			}

			snesRAM[0x4306 + (dmaChannel * 0x10)] = 0;
			snesRAM[0x4305 + (dmaChannel * 0x10)] = 0;
			snesRAM[0x4303 + (dmaChannel * 0x10)] = (aAdr >> 8) & 0xff;
			snesRAM[0x4302 + (dmaChannel * 0x10)] = aAdr & 0xff;
		}
	}

	snesRAM[0x420b] = 0x00;
	accessTiming = true;

	// an interrupt arriving during the DMA is served after the next instruction
	if (pCPU) pCPU->delayInterruptsAfterDMA();
}

void mmu::resetHDMA(bool midFrame)
{
	midFrame = midFrame;
	// the table reads are not CPU accesses (HDMA time is not charged to the CPU yet)
	scopedNoAccessTiming noTiming(accessTiming);

	bool hdmaEnabled = false;
	for (int i = 0; i < 8; i++) 
	{
		if (HDMAS[i].enabled) hdmaEnabled = true;
		HDMAS[i].doTransfer = false;
		HDMAS[i].terminated = false;
	}
	
	if (!hdmaEnabled) return;

	// init

	for (unsigned char dma_id = 0; dma_id < 8; dma_id++)
	{
		if (HDMAS[dma_id].enabled)
		{
			HDMAS[dma_id].aaddress = (snesRAM[0x4304 + (dma_id * 0x10)] << 16) | (snesRAM[0x4303 + (dma_id * 0x10)] << 8) | snesRAM[0x4302 + (dma_id * 0x10)];
			HDMAS[dma_id].address = HDMAS[dma_id].aaddress & 0xffff;	// the table address is 16 bits, it wraps in its bank
			HDMAS[dma_id].addressing_mode = (snesRAM[0x4300 + (dma_id * 0x10)] >> 6) & 1;
			HDMAS[dma_id].dma_mode = snesRAM[0x4300 + (dma_id * 0x10)] & 0b111;
			HDMAS[dma_id].indBank = snesRAM[0x4307 + (dma_id * 0x10)];
			HDMAS[dma_id].bAdr = snesRAM[0x4301 + (dma_id * 0x10)];
			HDMAS[dma_id].aBank = snesRAM[0x4304 + (dma_id * 0x10)];
			HDMAS[dma_id].fromB = (snesRAM[0x4300 + (dma_id * 0x10)]) & 0x80;
			HDMAS[dma_id].repCount = read8((HDMAS[dma_id].aBank << 16) | (HDMAS[dma_id].address++ & 0xffff));

			if (HDMAS[dma_id].repCount == 0) HDMAS[dma_id].terminated = true;

			if (HDMAS[dma_id].addressing_mode==1)
			{
				HDMAS[dma_id].size = read8((HDMAS[dma_id].aBank << 16) | (HDMAS[dma_id].address++ & 0xffff));
				HDMAS[dma_id].size |= read8((HDMAS[dma_id].aBank << 16) | (HDMAS[dma_id].address++ & 0xffff)) << 8;
			}
			
			/*if (midFrame == false)*/ HDMAS[dma_id].doTransfer = true;
			hdmaStoreToRegisters(dma_id);
		}
	}
}

// the HDMA state of a channel is in its registers: table address $43x8/9, line counter $43xA, indirect address $43x5/6
void mmu::hdmaLoadFromRegisters(int ch)
{
	const unsigned char* r = &snesRAM[0x4300 + ch * 0x10];
	HDMAS[ch].dma_mode = r[0] & 0x07;
	HDMAS[ch].addressing_mode = (r[0] >> 6) & 1;
	HDMAS[ch].fromB = r[0] & 0x80;
	HDMAS[ch].bAdr = r[1];
	HDMAS[ch].aBank = r[4];
	HDMAS[ch].size = r[5] | (r[6] << 8);
	HDMAS[ch].indBank = r[7];
	HDMAS[ch].address = r[8] | (r[9] << 8);
	HDMAS[ch].repCount = r[0x0a];
	HDMAS[ch].doTransfer = false;
}

void mmu::hdmaStoreToRegisters(int ch)
{
	unsigned char* r = &snesRAM[0x4300 + ch * 0x10];
	r[5] = HDMAS[ch].size & 0xff;
	r[6] = (HDMAS[ch].size >> 8) & 0xff;
	r[8] = HDMAS[ch].address & 0xff;
	r[9] = (HDMAS[ch].address >> 8) & 0xff;
	r[0x0a] = HDMAS[ch].repCount;
}

void mmu::dma_transferByte(unsigned short int aAdr, unsigned char aBank, unsigned char bAdr, bool fromB) 
{
	bool validB = !(bAdr == 0x80 && (aBank == 0x7e || aBank == 0x7f || 
		(
		(aBank < 0x40 || (aBank >= 0x80 && aBank < 0xc0)) && aAdr < 0x2000
		)));

	bool validA = !((aBank < 0x40 || (aBank >= 0x80 && aBank < 0xc0)) && (
		aAdr == 0x420b || aAdr == 0x420c || (aAdr >= 0x4300 && aAdr < 0x4380) || (aAdr >= 0x2100 && aAdr < 0x2200)
		));

	if (fromB) 
	{
		unsigned char val = validB ? read8(0x2100+bAdr) : 0x00;
		if (validA) write8((aBank << 16) | aAdr, val);
	}
	else 
	{
		unsigned char val = validA ? read8((aBank << 16) | aAdr) : 0x00;
		if (validB) write8(0x2100+bAdr, val);
	}
}

void mmu::executeHDMA()
{
	// the transfers are not CPU accesses (HDMA time is not charged to the CPU yet)
	scopedNoAccessTiming noTiming(accessTiming);

	const int bAdrOffsets[8][4] = {
	  {0, 0, 0, 0},
	  {0, 1, 0, 1},
	  {0, 0, 0, 0},
	  {0, 0, 1, 1},
	  {0, 1, 2, 3},
	  {0, 1, 0, 1},
	  {0, 0, 0, 0},
	  {0, 0, 1, 1}
	};

	const int transferLength[8] = {
	  1, 2, 2, 4, 4, 4, 2, 4
	};

	bool hdmaActive = false;
	int lastActive = 0;
	for (int i = 0; i < 8; i++) 
	{
		if (HDMAS[i].enabled)
		{
			hdmaActive = true;
			if (!HDMAS[i].terminated) lastActive = i;
		}
	}

	if (!hdmaActive) return;

	for (int i = 0; i < 8; i++) 
	{
		if (HDMAS[i].enabled && (!HDMAS[i].terminated))
		{
			if (HDMAS[i].doTransfer)
			{
				//HDMAS[i].bAdr = snesRAM[0x4301 + (i * 0x10)];
				//HDMAS[i].aBank = snesRAM[0x4304 + (i * 0x10)];
				//HDMAS[i].fromB = (snesRAM[0x4300 + (i * 0x10)]) & 0x80;

				//HDMAS[i].addressing_mode = (snesRAM[0x4300 + (i * 0x10)] >> 6) & 1;
				//HDMAS[i].dma_mode = snesRAM[0x4300 + (i * 0x10)] & 0b111;
				//HDMAS[i].indBank = snesRAM[0x4307 + (i * 0x10)];
				//HDMAS[i].repCount = read8((HDMAS[dma_id].aBank << 16) | (HDMAS[dma_id].address++ & 0xffff));

				// the hardware reads the transfer mode, direction and B bus address registers at every transfer,
				// not only when the channel is set up: a game can change them during the frame.
				// E.g. Earthworm Jim 2 points channel 0 to $2140 (the APU ports) at line 8, after the HDMA init
				// of the frame, to stream sound data to the SPC700 one word per scanline
				HDMAS[i].bAdr = snesRAM[0x4301 + (i * 0x10)];
				HDMAS[i].dma_mode = snesRAM[0x4300 + (i * 0x10)] & 0b111;
				HDMAS[i].fromB = (snesRAM[0x4300 + (i * 0x10)]) & 0x80;

				for (int j = 0; j < transferLength[HDMAS[i].dma_mode]; j++)
				{
					if (HDMAS[i].addressing_mode == 1)
					{
						dma_transferByte(
							(unsigned short int)(HDMAS[i].size++), HDMAS[i].indBank,
							(unsigned char)(HDMAS[i].bAdr + bAdrOffsets[HDMAS[i].dma_mode][j]), HDMAS[i].fromB
						);
					}
					else 
					{
						dma_transferByte(
							(unsigned short int)(HDMAS[i].address++), HDMAS[i].aBank,
							(unsigned char)(HDMAS[i].bAdr + bAdrOffsets[HDMAS[i].dma_mode][j]), HDMAS[i].fromB
						);
					}
				}
			}
		}
	}
	
	for (int i = 0; i < 8; i++) 
	{
		if (HDMAS[i].enabled && (!HDMAS[i].terminated))
		{
			HDMAS[i].repCount--;
			HDMAS[i].doTransfer = HDMAS[i].repCount & 0x80;

			unsigned char newRepCount = read8((HDMAS[i].aBank << 16) | (HDMAS[i].address & 0xffff));
			if ((HDMAS[i].repCount & 0x7f) == 0) 
			{
				HDMAS[i].repCount = newRepCount;
				HDMAS[i].address++;
				if (HDMAS[i].addressing_mode==1)
				{
					if (HDMAS[i].repCount == 0 && i == lastActive)
					{
						HDMAS[i].size = 0;
					}
					else 
					{
						HDMAS[i].size = read8((HDMAS[i].aBank << 16) | (HDMAS[i].address++ & 0xffff));
					}
					HDMAS[i].size |= read8((HDMAS[i].aBank << 16) | (HDMAS[i].address++ & 0xffff)) << 8;
				}
				if (HDMAS[i].repCount == 0) HDMAS[i].terminated = true;
				HDMAS[i].doTransfer = true;
			}
			hdmaStoreToRegisters(i);
		}
	}
}

void mmu::write8(unsigned int address, unsigned char val)
{
	addAccessTime(address);
	syncAPUPorts(address, false);

	bool dspSR = false;
	if (dspDecode(address, dspSR))
	{
		cpuOpenBus = val;
		dspCatchUp();
		if (!dspSR) dsp->writeDR(val); // SR is read only
		return;
	}

	if (sdd1Write(address, val))
	{
		cpuOpenBus = val;
		return;
	}

	if (sa1Chip)
	{
		if (sa1::isSharedAddress(address)) sa1CatchUp();
		if (sa1Chip->cpuWrite(address, val))
		{
			cpuOpenBus = val;
			sa1UpdateIRQ();
			return;
		}
	}

	if (gsuWrite(address, val))
	{
		cpuOpenBus = val;
		return;
	}

	cpuOpenBus = val;


	unsigned char bank_nr = (unsigned char)(address >> 16);
	unsigned short int adr = address & 0xffff;

	if ( (adr < 0x8000) && ((bank_nr < 0x40) || (bank_nr >= 0x80 && bank_nr < 0xc0)) )
	{
		//	WRAM
		if (adr < 0x2000)
		{
			snesRAM[0x7e0000 + adr] = val;
			//snesRAM[adr] = val;
			//return;
		}
		else if (adr == 0x2100)
		{
			// 2100h - INIDISP - Display Control 1
			//glbTheLogger.logMsg("Writing [" + std::to_string(val) + "] to 0x2100 (INIDISP - Display Control 1)");
			pPPU->setINIDISP(val);
			return;
		}
		else if (adr == 0x2101)
		{
			// 2101h - OBSEL - Object Size and Object Base
			//glbTheLogger.logMsg("Writing [" + std::to_string(val) + "] to 0x2101 (OBSEL - Object Size and Object Base)");
			pPPU->setOBSEL(val);
			return;
		}
		else if (adr == 0x2102)
		{
			// 2102h/2103h - OAMADDL/OAMADDH - OAM Address and Priority Rotation (W)
			pPPU->writeOAMAddressLow(val);
			return;
		}
		else if (adr == 0x2103)
		{
			// 2102h/2103h - OAMADDL/OAMADDH - OAM Address and Priority Rotation (W)
			pPPU->writeOAMAddressHigh(val);
			return;
		}
		else if (adr == 0x2104)
		{
			// 2104h - OAMDATA - OAM Data Write(W)
			pPPU->writeOAM(val);
			return;
		}
		else if (adr == 0x2106)
		{
			// 2106h - MOSAIC - Mosaic Size and Mosaic Enable (W)
			pPPU->writeMosaic(val);
			return;
		}
		else if (adr == 0x4201)
		{
			// WRIO - programmable I/O port: bit 7 going from 1 to 0 latches the H/V counters
			if ((wrio & 0x80) && !(val & 0x80)) latchCounters();
			wrio = val;
			snesRAM[adr] = val;
			return;
		}
		else if (adr == 0x4200)
		{
			// NMITIMEN - Interrupt Enable and Joypad Request (W)
			//glbTheLogger.logMsg("Writing [" + std::to_string(val) + "] to 0x4200 (NMITIMEN - Interrupt Enable and Joypad Request)");
			const bool vIrqWasActive = isVOnlyIRQConditionTrue();
			const bool nmiWasEnabled = (nmiTimen & 0x80) != 0;
			nmiTimen = val;
			// enabling the NMI while the NMI flag is set (vblank started, $4210 not read yet) triggers it at once (the games turn the NMI off and on again
			// around their critical code: if the vblank begins in between, the NMI is taken when it is enabled again).
			// Without it the vblank routine is skipped for a frame, e.g. Daffy Duck (HDMA not enabled, flickering background)
			if (!nmiWasEnabled && (val & 0x80) && nmiFlag && pCPU)
			{
				// the write happens in the last cycle of the instruction: the NMI is taken after the next one
				pCPU->triggerNMI();
				pCPU->delayInterruptsAfterDMA();
			}
			vIrqEnabled= val & 0x20;
			hIrqEnabled= val & 0x10;
			if (!vIrqEnabled && !hIrqEnabled)
			{
				// disabling the H/V timer acknowledges a pending timer IRQ
				irqTriggered = false;
				if (pCPU) pCPU->clearIRQ();
			}
			checkVIRQEnabledMidScanline(vIrqWasActive);
			return;
		}
		else if (adr == 0x2180)
		{
			// WMDATA - WRAM Data Read/Write (R/W)
			unsigned int waddr = (wram281x[0] | (wram281x[1] << 8) | (wram281x[2] << 16)) & 0x1ffff;
			snesRAM[0x7e0000 + waddr] = val;
			//snesRAM[waddr] = val;
			waddr += 1; waddr &= 0x1ffff;
			wram281x[0] = waddr & 0xff;
			wram281x[1] = (waddr>>8) & 0xff;
			wram281x[2] = (waddr>>16) & 0xff;
			return;
		}
		else if ((adr == 0x2181) || (adr == 0x2182) || (adr == 0x2183))
		{
			unsigned int byte = adr - 0x2181;
			wram281x[byte] = val;
			return;
		}
		else if (adr == 0x4207)
		{
			hIrqTimer = (hIrqTimer & 0x100) | val;
			return;
		}
		else if (adr == 0x4208)
		{
			hIrqTimer = (hIrqTimer & 0x0ff) | ((val & 1) << 8);
			return;
		}
		else if (adr == 0x4209)
		{
			const bool vIrqWasActive = isVOnlyIRQConditionTrue();
			vIrqTimer = (vIrqTimer & 0x100) | val;
			checkVIRQEnabledMidScanline(vIrqWasActive);
			return;
		}
		else if (adr == 0x420a)
		{
			const bool vIrqWasActive = isVOnlyIRQConditionTrue();
			vIrqTimer = (vIrqTimer & 0x0ff) | ((val & 1) << 8);
			checkVIRQEnabledMidScanline(vIrqWasActive);
			return;
		}
		else if (adr == 0x420B)
		{
			// DMA start reg
			DMAstart(val);
			return;
		}
		else if (adr == 0x420D)
		{
			// MEMSEL - Memory-2 Waitstate Control: bit 0 FastROM (6 master clocks for ROM in banks 80h-FFh)
			fastRom = (val & 0x01) != 0;
			return;
		}
		else if (((adr & 0xff80) == 0x4300) && ((adr & 0x0f) == 0x05 || (adr & 0x0f) == 0x06 || (adr & 0x0f) == 0x08 || (adr & 0x0f) == 0x09 || (adr & 0x0f) == 0x0a))
		{
			// HDMA indirect address, table address, line counter: the registers are the channel state
			snesRAM[adr] = val;
			const int ch = (adr >> 4) & 0x07;
			switch (adr & 0x0f)
			{
				case 0x05: HDMAS[ch].size = (HDMAS[ch].size & 0xff00) | val; break;
				case 0x06: HDMAS[ch].size = (HDMAS[ch].size & 0x00ff) | (val << 8); break;
				case 0x08: HDMAS[ch].address = (HDMAS[ch].address & 0xffff00) | val; break;
				case 0x09: HDMAS[ch].address = (HDMAS[ch].address & 0xff00ff) | (val << 8); break;
				case 0x0a: HDMAS[ch].repCount = val; break;
			}
			return;
		}
		else if (adr == 0x420C)
		{
			// HDMAEN - HDMA enable. The channels are set up at the start of the frame (resetHDMA) if enabled then;
			// a channel enabled during the frame is not set up again, it goes on from its registers (table address,
			// line counter, indirect address), as left by the previous HDMA or written by the game.
			// E.g. Yoshi's Island enables HDMA at line 6 with the line counter at 1: the first table entry is loaded
			// at line 7 and transferred at line 8 (a setup here would transfer it one line early)
			for (int i = 0; i < 8; i++)
			{
				const bool enable = ((val >> i) & 1) != 0;
				if (enable && !HDMAS[i].enabled) hdmaLoadFromRegisters(i);
				HDMAS[i].hdmaEnable(enable);
			}
			return;
		}
		else if (adr == 0x2105)
		{
			//glbTheLogger.logMsg("Writing [" + std::to_string(val) + "] to 0x2105 (BG Mode and Character Size Register)");
			pPPU->writeRegister(0x2105, val);
			return;
		}
		else if ((adr == 0x2107) || (adr == 0x2108) || (adr == 0x2109) || (adr == 0x210A))
		{
			//int bgid = adr - 0x2107 +1;
			//glbTheLogger.logMsg("Writing [" + strr.str() + "] for BG"+std::to_string(bgid)+" (BGx Screen Base and Screen Size)");
			pPPU->writeRegister(adr, val);
			return;
		}
		else if (adr == 0x2121)
		{
			//glbTheLogger.logMsg("Writing [" + std::to_string(val) + "] to 0x2121 (CGRAM index)");
			pPPU->writeRegister(0x2121, val);
			cgramAddress = val << 1;
			return;
		}
		else if (adr == 0x2122)
		{
			// write to cgram
			pPPU->writeRegister(0x2122, val);
			cgramAddress = (cgramAddress + 1) & (0x200 - 1);
			return;
		}
		else if (adr == 0x2123)
		{
			// Enable (ABCD) and Invert (abcd) windows for BG1 (AB) and BG2 (CD)
			pPPU->writeRegister(0x2123, val);
			return;
		}
		else if (adr == 0x2124)
		{
			// Enable (EFGH) and Invert (efgh) windows for BG3 (EF) and BG2 (GH)
			pPPU->writeRegister(0x2124, val);
			return;
		}
		else if (adr == 0x2125)
		{
			// WOBJSEL - Window Mask Settings for OBJ and Color Window ($2125 write)
			pPPU->writeRegister(0x2125, val);
			return;
		}
		else if (adr == 0x2126)
		{
			// window 1 left position
			pPPU->writeRegister(0x2126, val);
			return;
		}
		else if (adr == 0x2127)
		{
			// window 1 right position
			pPPU->writeRegister(0x2127, val);
			return;
		}
		else if (adr == 0x2128)
		{
			// window 2 left position
			pPPU->writeRegister(0x2128, val);
			return;
		}
		else if (adr == 0x2129)
		{
			// window 2 right position
			pPPU->writeRegister(0x2129, val);
			return;
		}
		else if (adr == 0x212d)
		{
			// write to sub screen designation 
			pPPU->writeRegister(0x212d, val);
			return;
			}
		else if ((adr == 0x212a) || (adr == 0x212b))
		{
			// WBGLOG / WOBJLOG - window mask logic
			pPPU->writeRegister(adr, val);
			return;
		}
		else if (adr == 0x212e)
		{
			// main screen layer window enable
			pPPU->writeRegister(0x212e, val);
			return;
		}
		else if (adr == 0x212f)
		{
			// subscreen layer window enable
			pPPU->writeRegister(0x212f, val);
			return;
			}
		else if (adr == 0x2115)
		{
			//glbTheLogger.logMsg("Writing [" + std::to_string(val) + "] to 0x2115 (VRAM Address Increment Mode)");
			pPPU->writeRegister(0x2115, val);
			return;
		}
		else if (adr == 0x2116)
		{
			//glbTheLogger.logMsg("Writing [" + strr.str() + "] to 0x2116 (VRAM Address Lower)");
			pPPU->writeRegister(0x2116, val);
			return;
		}
		else if (adr == 0x2117)
		{
			//glbTheLogger.logMsg("Writing [" + strr.str() + "] to 0x2117 (VRAM Address Upper)");
			pPPU->writeRegister(0x2117, val);
			return;
		}
		else if (adr == 0x2118)
		{
			//glbTheLogger.logMsg("Writing [" + std::to_string(val) + "] to 0x2118 (VRAM data write lower 8-bit)");
			pPPU->writeRegister(0x2118, val);
			return;
		}
		else if (adr == 0x2119)
		{
			//glbTheLogger.logMsg("Writing [" + std::to_string(val) + "] to 0x2118 (VRAM data write upper 8-bit)");
			pPPU->writeRegister(0x2119, val);
			return;
		}
		else if (adr == 0x211a)
		{
			// 211Ah - M7SEL   - Rotation/Scaling Mode Settings
			pPPU->writeM7SEL(val);
			return;
		}
		else if ((adr == 0x211b) || (adr == 0x211c) || (adr == 0x211d) || (adr == 0x211e)|| (adr==0x211f)|| (adr==0x2120))
		{
			pPPU->writeM7Matrix(adr - 0x211b, val);
			return;
		}
		else if (adr == 0x210B)
		{
			//glbTheLogger.logMsg("Writing [" + std::to_string(val) + "] to 0x210B (BG tile base address lower)");
			pPPU->writeRegister(0x210B, val);
			return;
		}
		else if (adr == 0x210C)
		{
			//glbTheLogger.logMsg("Writing [" + std::to_string(val) + "] to 0x210C (BG tile base address upper)");
			pPPU->writeRegister(0x210C, val);
			return;
		}
		else if (adr == 0x212c)
		{
			//glbTheLogger.logMsg("Writing [" + std::to_string(val) + "] to 0x212C (TM - Main Screen Designation)");
			pPPU->writeRegister(adr, val);
			return;
		}
		else if ((adr == 0x210D) || (adr == 0x210F) || (adr == 0x2111) || (adr == 0x2113))
		{
			int bgid = (adr - 0x210D)>>1;
			//if (bgid==0) glbTheLogger.logMsg("Writing [" + std::to_string(val) + "] to BG "+std::to_string(bgid) + " scroll X");
			pPPU->writeBgScrollX(bgid, val);
			if (adr == 0x210d)
			{
				pPPU->writeM7HOFS(val);
			}
			return;
		}
		else if ((adr == 0x210E) || (adr == 0x2110) || (adr == 0x2112) || (adr == 0x2114))
		{
			int bgid = (adr - 0x210E)>>1;
			//if (bgid == 0) glbTheLogger.logMsg("Writing [" + std::to_string(val) + "] to BG " + std::to_string(bgid) + " scroll Y");
			pPPU->writeBgScrollY(bgid, val);
			if (adr == 0x210e)
			{
				pPPU->writeM7VOFS(val);
			}
			return;
		}
		else if (adr == 0x2130)
		{
			// 2130h - CGWSEL - Color Math Control Register A (W)
			pPPU->setCGWSEL(val);
			return;
		}
		else if (adr == 0x2131)
		{
			// 2131h - CGADSUB - Color Math Control Register B (W)
			pPPU->setCGADDSUB(val);
			return;
		}
		else if (adr == 0x2132)
		{
			// 2132h - COLDATA - Color Math Sub Screen Backdrop Color (W)
			pPPU->writeSubscreenFixedColor(val);
			return;
		}
		else if (adr == 0x2133)
		{
			// 2133h - SETINI - Display Control 2 (W)
			pPPU->setSETINI(val);
			return;
		}
		else if ((adr == 0x2140) || (adr == 0x2141) || (adr == 0x2142) || (adr == 0x2143))
		{
			//std::stringstream strstrVal;
			//strstrVal << std::hex << std::setw(2) << std::setfill('0') << (int)val;
			//glbTheLogger.logMsg("Write ["+strstrVal.str() + "] to APU port " + std::to_string(adr - 0x2140));
			pAPU->externalWrite8(adr, val);
			return;
		}
		else if (adr == 0x4016)
		{
			// 4016h/Write - JOYWR - Joypad Output (W)
			latchLine = val & 0x01;

			if (latchLine)
			{
				if (isKeyBPressed) latchedState |= 0x100;
				else latchedState &= ~0x100;
				if (isKeyYPressed) latchedState |= 0x200;
				else latchedState &= ~0x200;
				if (isKeyLPressed) latchedState |= 0x400;
				else latchedState &= ~0x400;
				if (isKeyRPressed) latchedState |= 0x800;
				else latchedState &= ~0x800;

				if (isKeyUpPressed) latchedState |= 0x10;
				else latchedState &= ~0x10;
				if (isKeyDownPressed) latchedState |= 0x20;
				else latchedState &= ~0x20;
				if (isKeyLeftPressed) latchedState |= 0x040;
				else latchedState &= ~0x40;
				if (isKeyRightPressed) latchedState |= 0x80;
				else latchedState &= ~0x80;
				
				if (isKeyAPressed) latchedState |= 0x01;
				else latchedState &= ~0x01;
				if (isKeyXPressed) latchedState |= 0x02;
				else latchedState &= ~0x02;

				if (isKeySelectPressed) latchedState |= 0x4;
				else latchedState &= ~0x4;
				if (isKeyStartPressed) latchedState |= 0x8;
				else latchedState &= ~0x8;
			}

			return;
		}
		else if (adr == 0x4202)			//	CPU MATH - WRMPYA - Multiplicand
		{
			snesRAM[adr] = val;
			return;
		}
		else if (adr == 0x4203)			//	CPU MATH - WRMPYB - Multiplier & Start Multiplication
		{
			snesRAM[adr] = val;
			snesRAM[0x4216] = (val * snesRAM[0x4202]) & 0xff;
			snesRAM[0x4217] = (val * snesRAM[0x4202]) >> 8;
			snesRAM[0x4214] = val;
			snesRAM[0x4215] = 0x00;
			return;
		}
		else if (adr == 0x4204)			//	CPU MATH - WRDIVL - 16 Bit Dividend (lower 8 Bit)
		{
			snesRAM[adr] = val;
			return;
		}
		else if (adr == 0x4205)			//	CPU MATH - WRDIVH - 16 Bit Dividend (upper 8 Bit)
		{
			snesRAM[adr] = val;
			return;
		}
		else if (adr == 0x4206)			//	CPU MATH - WRDIVB - 8 Bit Divisor & Start Division
		{
			snesRAM[adr] = val;
			if (!val) 
			{			
				//	Division by zero, return 0xFFFF as Result, Remainder is Dividend
				snesRAM[0x4214] = 0xff;
				snesRAM[0x4215] = 0xff;
				snesRAM[0x4216] = snesRAM[0x4204];
				snesRAM[0x4217] = snesRAM[0x4205];
				return;
			}
			snesRAM[0x4214] = (unsigned short int)(((snesRAM[0x4205] << 8) | snesRAM[0x4204]) / val) & 0xff;
			snesRAM[0x4215] = (unsigned short int)(((snesRAM[0x4205] << 8) | snesRAM[0x4204]) / val) >> 8;
			snesRAM[0x4216] = (unsigned short int)(((snesRAM[0x4205] << 8) | snesRAM[0x4204]) % val) & 0xff;
			snesRAM[0x4217] = (unsigned short int)(((snesRAM[0x4205] << 8) | snesRAM[0x4204]) % val) >> 8;
			return;
		}
		else if (
					isHiRom && 
					hasSRAM &&
					( (((bank_nr >= 0x20) && (bank_nr <= 0x3f))) || (((bank_nr >= 0xa0) && (bank_nr <= 0xbf))) ) &&
					(adr>=0x6000)
					)
		{
			// SRAM
			//glbTheLogger.logMsg("Writing "+std::to_string(val)+" on SRAM addr "+std::to_string(adr));
			sram[hiRomSramOffset(bank_nr, adr)] = val;
			return;
		}

		snesRAM[adr] = val;
	}
	else
	{
		if (
			(!isHiRom) && 
			hasSRAM && 
			isLoRomSram(bank_nr, adr)
		   )
		{
			sram[adr % sramSize] = val;
		}
		else if ((bank_nr == 0x7e) || (bank_nr == 0x7f))
		{
			// WRAM
			snesRAM[address] = val;
		}
		// everything else is ROM: writes are ignored (e.g. Lamborghini American Challenge clears bank 0 up to $FFFF at boot)
	}
}

// unmapped addresses in banks $00-$3F/$80-$BF (lower 32K): reading them returns the CPU open bus
bool mmu::isOpenBusAddress(unsigned short int adr)
{
	return ((adr >= 0x2000) && (adr < 0x2100)) ||
		((adr >= 0x2181) && (adr < 0x4000)) ||
		((adr >= 0x4000) && (adr < 0x4016)) ||
		((adr >= 0x4018) && (adr < 0x4210)) || // $4200-$420F are write-only registers
		((adr >= 0x4220) && (adr < 0x4300)) ||
		(adr >= 0x4380);
}

unsigned char mmu::read8(unsigned int address)
{
	addAccessTime(address);
	syncAPUPorts(address, true);

	// every value read goes through the data bus, which keeps it (open bus)
	const unsigned char val = readBus(address);
	cpuOpenBus = val;
	return val;
}

unsigned char mmu::readBus(unsigned int address)
{
	bool dspSR = false;
	if (dspDecode(address, dspSR))
	{
		dspCatchUp();
		return dspSR ? dsp->readSR() : dsp->readDR();
	}

	unsigned char gsuVal = 0;
	if (sa1Chip)
	{
		if (sa1::isSharedAddress(address)) sa1CatchUp();
		if (sa1Chip->cpuRead(address, cpuOpenBus, gsuVal))
		{
			sa1UpdateIRQ();
			return gsuVal;
		}
	}
	if (gsuRead(address, gsuVal)) return gsuVal;
	if (sdd1Read(address, gsuVal)) return gsuVal;

	unsigned char bank_nr = (unsigned char)(address >> 16);
	unsigned short int adr = address & 0xffff;

	if ((adr < 0x8000) && ((bank_nr < 0x40) || (bank_nr >= 0x80 && bank_nr < 0xc0)))
	{
		//	WRAM
		if (adr < 0x2000)
		{
			return snesRAM[0x7e0000 + adr];
		}
		else if (adr == 0x2180)
		{
			// WMDATA - WRAM Data Read/Write (R/W)
			unsigned int waddrRet = wram281x[0] | (wram281x[1] << 8) | (wram281x[2] << 16) & 0x1ffff;
			unsigned int waddr = waddrRet;
			waddr += 1; waddr &= 0x1ffff;
			wram281x[0] = waddr & 0xff;
			wram281x[1] = (waddr >> 8) & 0xff;
			wram281x[2] = (waddr >> 16) & 0xff;
			return snesRAM[0x7e0000 + waddrRet];
		}
		else if ((adr == 0x2134) || (adr == 0x2135) || (adr == 0x2136))
		{
			return pPPU->openBus = pPPU->getMPY(adr);
		}
		else if (adr == 0x2138)
		{
			//	PPU - RDOAM - Read OAM Data (R)
			//PPU_readOAM();
			//glbTheLogger.logMsg("Error: reading from 2138");
			return pPPU->openBus = pPPU->readOAM();
		}
		else if ((adr == 0x2139) || (adr == 0x213a))
		{
			return pPPU->openBus = pPPU->vmDataRead(adr);
		}
		else if (adr == 0x213b)
		{
			//	PPU - CGDATA - Palette CGRAM Data Read (R)
			// low byte, then high byte (its bit 7 is PPU2 open bus)
			const unsigned char cgVal = pPPU->cgramRead(cgramAddress);
			if (!(cgramAddress & 0x01)) pPPU->m_ppu2_open_bus = cgVal;
			else pPPU->m_ppu2_open_bus = (pPPU->m_ppu2_open_bus & 0x80) | (cgVal & 0x7f);

			cgramAddress = (cgramAddress + 1) & (0x200 - 1);
			return pPPU->m_ppu2_open_bus;
		}
		else if (adr == 0x2137)
		{
			// 2137h - SLHV - Latch H/V-Counter by Software (R)
			if (wrio & 0x80) latchCounters();
			return cpuOpenBus;
		}
		else if (adr == 0x213c)
		{
			// 213Ch - OPHCT - Horizontal Counter Latch (R): low byte, then bit 8 (PPU2 open bus in bits 1-7)
			const int hPos = latchedH;
			if (m_read_ophct)
			{
				pPPU->m_ppu2_open_bus &= 0xfe;
				pPPU->m_ppu2_open_bus |= (hPos >> 8) & 0x01;
			}
			else
			{
				pPPU->m_ppu2_open_bus = hPos & 0xff;
			}
			m_read_ophct ^= 1;
			return pPPU->m_ppu2_open_bus;
		}
		else if (adr == 0x213d)
		{
			// 213Dh - OPVCT - Vertical Counter Latch (R): low byte, then bit 8 (PPU2 open bus in bits 1-7)
			const int curScanline = latchedV;
			if (m_read_opvct)
			{
				pPPU->m_ppu2_open_bus &= 0xfe;
				pPPU->m_ppu2_open_bus |= (curScanline >> 8) & 0x01;
			}
			else
			{
				pPPU->m_ppu2_open_bus = curScanline & 0xff;
			}
			m_read_opvct ^= 1;
			return pPPU->m_ppu2_open_bus;
		}
		else if (adr == 0x213e)
		{
			// 213Eh - STAT77 - PPU1 status: time over, range over, PPU1 open bus bit 4, version 1
			pPPU->openBus = pPPU->readSTAT77();
			return pPPU->openBus;
		}
		else if (adr == 0x213f)
		{
			m_read_opvct = false;
			m_read_ophct = false;

			unsigned char retval = 0x03;
			if (standard == 1) retval |= 0x10;

			// 213Fh - STAT78: bit 7 interlace field, bit 6 counters latched (cleared by this read when WRIO bit 7 is 1),
			// bit 5 PPU2 open bus, bit 4 PAL, bits 0-3 version
			pPPU->m_stat78 = (pPPU->m_stat78 & ~0x3f) | (pPPU->m_ppu2_open_bus & 0x20) | retval;
			pPPU->m_ppu2_open_bus = pPPU->m_stat78;
			if (wrio & 0x80) pPPU->m_stat78 &= ~0x40;

			return pPPU->m_ppu2_open_bus;
		}
		else if ((adr == 0x2140) || (adr == 0x2141) || (adr == 0x2142) || (adr == 0x2143))
		{
			return pAPU->externalRead8(adr);
		}
		else if (adr == 0x4016)
		{
			// 4016h / Read - JOYA - Joypad Input Register A(R)
			// manual reading

			if (latchLine) 
			{
				if (isKeyBPressed) latchedState |= 0x100;
				else latchedState &= ~0x100;
				if (isKeyYPressed) latchedState |= 0x200;
				else latchedState &= ~0x200;
				if (isKeyLPressed) latchedState |= 0x400;
				else latchedState &= ~0x400;
				if (isKeyRPressed) latchedState |= 0x800;
				else latchedState &= ~0x800;

				if (isKeyUpPressed) latchedState |= 0x10;
				else latchedState &= ~0x10;
				if (isKeyDownPressed) latchedState |= 0x20;
				else latchedState &= ~0x20;
				if (isKeyLeftPressed) latchedState |= 0x040;
				else latchedState &= ~0x40;
				if (isKeyRightPressed) latchedState |= 0x80;
				else latchedState &= ~0x80;

				if (isKeyAPressed) latchedState |= 0x01;
				else latchedState &= ~0x01;
				if (isKeyXPressed) latchedState |= 0x02;
				else latchedState &= ~0x02;

				if (isKeySelectPressed) latchedState |= 0x4;
				else latchedState &= ~0x4;
				if (isKeyStartPressed) latchedState |= 0x8;
				else latchedState &= ~0x8;
			}

			unsigned char ret = latchedState & 1;
			latchedState >>= 1;
			latchedState |= 0x8000;

			// bits 2-7 are open bus
			ret |= (cpuOpenBus & 0xfc);

			return ret;
		}
		else if (adr == 0x4017)
		{
			// 4017h/Read - JOYB - Joypad Input Register B (R)
			// nothing is connected to port 2: data bits read 0 (games check the controller signature, see College Slam),
			// bits 2-4 always 1, bits 5-7 open bus
			return 0x1c | (cpuOpenBus & 0xe0);
		}
		else if (adr == 0x4210)
		{
			// RDNMI: bit 7 NMI flag (cleared by the read), bits 6-4 open bus, bits 3-0 CPU version (2)
			// the vblank can start during this instruction, before this access: the flag is seen (and cleared) now.
			// Without this a loop polling RDNMI would never see it when the NMI handler reads RDNMI too
			bool res = nmiFlag;
			if (!res && !nmiFlagReadEarly && pPPU->vblankStartsWithin(getElapsedInInstruction()))
			{
				res = true;
				nmiFlagReadEarly = true;
			}
			if (res)
			{
				nmiFlag = false;
			}
			return (res << 7) | (cpuOpenBus & 0x70) | 0x02;
		}
		else if (adr == 0x4211)
		{
			//	PPU Interrupts - H/V-Timer IRQ Flag (R) [Read/Ack] - TODO
			unsigned char val = ((vIrqEnabled||hIrqEnabled) && irqTriggered) << 7;
			irqTriggered = false;
			// reading TIMEUP acknowledges the IRQ: it won't fire later if it was masked by the I flag
			if (pCPU) pCPU->clearIRQ();
			// bits 0-6 are open bus
			return val | (cpuOpenBus & 0x7f);
		}
		else if (adr == 0x4212)
		{
			//	PPU Interrupts - H/V-Blank Flag and Joypad Busy Flag (R) - TODO
			unsigned char res = 0;
			if (pPPU->isVBlankActive()) res |= 0x80;
			if (pPPU->getHClock() > 1096) res |= 0x40;
			return res;
		}
		else if (adr == 0x4218)
		{
			unsigned char res = 0;
			if (isKeyAPressed)
			{
				res |= 0x80;
			}
			if (isKeyXPressed)
			{
				res |= 0x40;
			}
			if (isKeyLPressed)
			{
				res |= 0x20;
			}
			if (isKeyRPressed)
			{
				res |= 0x10;
			}

			return res;
		}
		else if (adr == 0x4219)
		{
			unsigned char res = 0;
			if (isKeySelectPressed)
			{
				res |= 0x20;
			}
			if (isKeyStartPressed)
			{
				res |= 0x10;
			}
			if (isKeyRightPressed)
			{
				res |= 0x01;
			}
			if (isKeyLeftPressed)
			{
				res |= 0x02;
			}
			if (isKeyDownPressed)
			{
				res |= 0x04;
			}
			if (isKeyUpPressed)
			{
				res |= 0x08;
			}
			if (isKeyBPressed)
			{
				res |= 0x80;
			}
			if (isKeyYPressed)
			{
				res |= 0x40;
			}

			return res;
		}
		else if ((adr >= 0x421a) && (adr <= 0x421f))
		{
			// 421Ah-421Fh - JOY2/JOY3/JOY4 - auto read of port 2: nothing connected
			return 0;
		}
		else if ((adr == 0x430a) || (adr == 0x431a) || (adr == 0x432a) || (adr == 0x433a) || (adr == 0x434a) || (adr == 0x435a) || (adr == 0x436a) || (adr == 0x437a))
		{
			// 43xAh - NTRLx - HDMA Line - Counter(from current Table entry) (R / W)
			int hdmaChan = (adr & 0x70)>>4;
			return HDMAS[hdmaChan].repCount;
		}
		/*else if ((adr & 0xff0f) == 0x4300)
		{
			//glbTheLogger.logMsg("Warning: game reads from 0x43n0");
			unsigned char c = (adr & 0x70) >> 4;
			return snesRAM[0x4300 + (c * 0x10)];
		}
		else if ((adr & 0xff0f) == 0x4301)
		{
			//glbTheLogger.logMsg("Warning: game reads from 0x43n1");
			unsigned char c = (adr & 0x70) >> 4;
			return HDMAS[c].bAdr;
		}
		else if ((adr & 0xff0f) == 0x4302)
		{
			//glbTheLogger.logMsg("Warning: game reads from 0x43n2");
			unsigned char c = (adr & 0x70) >> 4;
			return HDMAS[c].aaddress & 0xff;
		}
		else if ((adr & 0xff0f) == 0x4303)
		{
			unsigned char c = (adr & 0x70) >> 4;
			return (unsigned char)(HDMAS[c].aaddress >> 8);
		}
		else if ((adr & 0xff0f) == 0x4304)
		{
			unsigned char c = (adr & 0x70) >> 4;
			return HDMAS[c].aBank;
		}
		else if ((adr & 0xff0f) == 0x4305)
		{
			unsigned char c = (adr & 0x70) >> 4;
			return HDMAS[c].size & 0xff;
		}
		else if ((adr & 0xff0f) == 0x4306)
		{
			unsigned char c = (adr & 0x70) >> 4;
			return (unsigned char)(HDMAS[c].size >> 8);
		}
		else if ((adr & 0xff0f) == 0x4307)
		{
			unsigned char c = (adr & 0x70) >> 4;
			return HDMAS[c].indBank;
		}*/
		//else if ((adr & 0xff0f) == 0x4308)
		//{
		//	unsigned char c = (adr & 0x70) >> 4;
		//	return HDMAS[c].tableAdr & 0xff;
		//}
		//else if ((adr & 0xff0f) == 0x4309)
		//{
		//	unsigned char c = (adr & 0x70) >> 4;
		//	return HDMAS[c].tableAdr >> 8;
		//}
		else if ((adr == 0x4214)|| (adr == 0x4215)|| (adr == 0x4216)|| (adr == 0x4217))
		{
			//4214h - RDDIVL - Unsigned Division Result(Quotient) (lower 8bit) (R)
			//4215h - RDDIVH - Unsigned Division Result(Quotient) (upper 8bit) (R)
			//4216h - RDMPYL - Unsigned Division Remainder / Multiply Product(lo.8bit) (R)
			//4217h - RDMPYH - Unsigned Division Remainder / Multiply Product(up.8bit) (R)
			return snesRAM[adr];
		}
		else if (
					isHiRom && 
					((((bank_nr >= 0x20) && (bank_nr <= 0x3f))) || (((bank_nr >= 0xa0) && (bank_nr <= 0xbf)))) &&
					hasSRAM &&
					(adr >= 0x6000))
		{
			// SRAM
			return sram[hiRomSramOffset(bank_nr, adr)];
		}
		else if ((adr >= 0x2144) && (adr < 0x2180))
		{
			// APU ports are mirrored every 4 bytes
			return pAPU->externalRead8(0x2140 + (adr & 0x03));
		}
		else if (adr >= 0x2100 && adr < 0x2140)
		{
			// write-only PPU registers: $21x4-6 and $21x8-A ($2104-$212A) return the last value read from PPU1, the others
			// the CPU data bus. Super Kick Boxing (J) turns the layers on and off with LDA $212C / AND or ORA / STA $212C:
			// it reads $21, the high byte of the address, that is BG1 only
			const unsigned short int low = adr & 0x0f;
			const bool ppu1Bus = (adr < 0x2130) && (((low >= 0x04) && (low <= 0x06)) || ((low >= 0x08) && (low <= 0x0a)));
			return ppu1Bus ? pPPU->openBus : cpuOpenBus;
		}
		else if (isOpenBusAddress(adr))
		{
			// unmapped: the data bus keeps the last value transferred (e.g. Home Alone jumps to $60xx and executes the open bus value as RTS)
			return cpuOpenBus;
		}
		else
		{
			return snesRAM[adr];
		}
	}
	else
	{
		// sram - some games (like tetris&dr.mario) complain if they find SRAM at this address, 
		// and refuse to run, thinking you are using a copier 
		if ((!isHiRom) && (!hasSRAM))
		{
			if ((bank_nr >= 0x70) && (bank_nr < 0x7e) && ((adr < 0x8000) || loRomSramWholeBank))
			{
				return 0;
			}
		}
		else if ((!isHiRom) && (hasSRAM))
		{
			if (isLoRomSram(bank_nr, adr))
			{
				return sram[adr % sramSize];
			}
			else return snesRAM[address];
		}

		return snesRAM[address];
	}

	//return snesRAM[address];
}

mmu::~mmu()
{
	saveSram();
	delete(snesRAM);
}

// writes the SRAM of the loaded ROM (if it has one) to its .srm file
void mmu::saveSram()
{
	if (hasSRAM && !sramFileName.empty()) // empty: RAM without battery
	{
		std::fstream fout(sramFileName, std::fstream::out | std::fstream::binary);
		fout.write(reinterpret_cast<const char*>(sram.data()), sram.size());
	}
}
