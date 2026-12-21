/* SA-1 coprocessor: bus, registers, DMA, character conversion, timer, arithmetic (see sa1.h) */

#include <algorithm>
#include "sa1.h"
#include "cpu5a22.h"

sa1::sa1()
{
}

sa1::~sa1()
{
}

void sa1::attach(const std::vector<unsigned char>& romImage, unsigned char* bwramData, unsigned int bwramBytes, bool isPal)
{
	rom = romImage;
	bwram = bwramData;
	bwramSize = bwramBytes;
	pal = isPal;
	core = std::make_unique<cpu5a22>(this, false);
	clock = 0;
	coreStopped = false;
	// at power on the SA-1 is held in reset (CCNT bit 5): the game sets the vectors, then releases it
	resb = true;
	updateSA1Irq();
}

//
// memory
//

// ROM offset of an address in 00-3F/80-BF:8000-FFFF (LoROM) or C0-FF (HiROM), through the Super MMC blocks.
// 00-1F/20-3F/80-9F/A0-BF use the blocks 0/1/2/3, or those of CXB/DXB/EXB/FXB if their bit 7 is set
unsigned int sa1::romOffset(unsigned int address) const
{
	const unsigned char bank = (unsigned char)(address >> 16);
	const unsigned short int adr = address & 0xffff;
	if ((bank & 0x40) == 0)
	{
		const int index = ((bank & 0x80) ? 2 : 0) + ((bank & 0x20) ? 1 : 0);
		const unsigned int block = (mmcBank[index] & 0x80) ? (mmcBank[index] & 0x07) : (unsigned int)index;
		return (block << 20) | ((bank & 0x1f) << 15) | (adr & 0x7fff);
	}
	const int index = (bank >> 4) & 0x03;
	return ((mmcBank[index] & 0x07u) << 20) | ((bank & 0x0f) << 16) | adr;
}

unsigned char sa1::romRead(unsigned int address) const
{
	if (rom.empty()) return 0;
	return rom[romOffset(address) % rom.size()];
}

// BW-RAM seen as a bitmap: every byte of the address space is a pixel, 2 or 4 bits of a BW-RAM byte (first pixel
// in the low bits)
unsigned char sa1::bitmapRead(unsigned int offset) const
{
	if (bitmap2bpp) return (bwramRead(offset >> 2) >> ((offset & 3) * 2)) & 0x03;
	return (bwramRead(offset >> 1) >> ((offset & 1) * 4)) & 0x0f;
}

void sa1::bitmapWrite(unsigned int offset, unsigned char val)
{
	if (bitmap2bpp)
	{
		const unsigned int shift = (offset & 3) * 2;
		const unsigned char b = bwramRead(offset >> 2);
		bwramWrite(offset >> 2, (unsigned char)((b & ~(0x03 << shift)) | ((val & 0x03) << shift)));
	}
	else
	{
		const unsigned int shift = (offset & 1) * 4;
		const unsigned char b = bwramRead(offset >> 1);
		bwramWrite(offset >> 1, (unsigned char)((b & ~(0x0f << shift)) | ((val & 0x0f) << shift)));
	}
}

bool sa1::isSharedAddress(unsigned int address)
{
	const unsigned char bank = (unsigned char)(address >> 16);
	const unsigned short int adr = address & 0xffff;
	if ((bank & 0x40) == 0) return ((adr >= 0x2200) && (adr < 0x2400)) || ((adr >= 0x3000) && (adr < 0x3800)) || ((adr >= 0x6000) && (adr < 0x8000));
	return (bank >= 0x40) && (bank < 0x50);
}

// SA-1 side read without side effects: ROM, BW-RAM, I-RAM (source of the variable length bit reads)
unsigned char sa1::peek(unsigned int address) const
{
	address &= 0xffffff;
	const unsigned char bank = (unsigned char)(address >> 16);
	const unsigned short int adr = address & 0xffff;
	if ((bank & 0x40) == 0)
	{
		if (adr >= 0x8000) return romRead(address);
		if ((adr >= 0x6000) && (adr < 0x8000)) return bwramRead(((bmap & 0x1f) << 13) | (adr & 0x1fff));
		if (adr < 0x0800) return iram[adr];
		if ((adr >= 0x3000) && (adr < 0x3800)) return iram[adr & 0x7ff];
		return 0;
	}
	if (bank >= 0xc0) return romRead(address);
	if (bank < 0x50) return bwramRead(((bank & 0x0f) << 16) | adr);
	return 0;
}

//
// SNES CPU side
//

bool sa1::cpuRead(unsigned int address, unsigned char openBus, unsigned char& val)
{
	const unsigned char bank = (unsigned char)(address >> 16);
	const unsigned short int adr = address & 0xffff;

	if ((bank & 0x40) == 0)
	{
		if ((adr >= 0x2200) && (adr < 0x2400)) { val = readRegisterSNES(adr, openBus); return true; }
		if ((adr >= 0x3000) && (adr < 0x3800)) { val = iram[adr & 0x7ff]; return true; }
		if ((adr >= 0x6000) && (adr < 0x8000))
		{
			const unsigned int offset = ((bmaps & 0x1f) << 13) | (adr & 0x1fff);
			val = cc1Active ? dmaCC1Read(offset) : bwramRead(offset);
			return true;
		}
		if (adr >= 0x8000)
		{
			// the SNES CPU NMI/IRQ vectors can be replaced by SNV/SIV (SCNT)
			if ((bank == 0) && snesNvsw && ((adr & 0xfffe) == 0xffea)) { val = (adr & 1) ? (unsigned char)(snv >> 8) : (unsigned char)snv; return true; }
			if ((bank == 0) && snesIvsw && ((adr & 0xfffe) == 0xffee)) { val = (adr & 1) ? (unsigned char)(siv >> 8) : (unsigned char)siv; return true; }
			val = romRead(address);
			return true;
		}
		return false;
	}
	if (bank >= 0xc0) { val = romRead(address); return true; }
	if (bank < 0x50)
	{
		const unsigned int offset = ((bank & 0x0f) << 16) | adr;
		val = cc1Active ? dmaCC1Read(offset) : bwramRead(offset);
		return true;
	}
	if (bank < 0x7e) { val = openBus; return true; }
	return false; // WRAM
}

bool sa1::cpuWrite(unsigned int address, unsigned char val)
{
	const unsigned char bank = (unsigned char)(address >> 16);
	const unsigned short int adr = address & 0xffff;

	if ((bank & 0x40) == 0)
	{
		if ((adr >= 0x2200) && (adr < 0x2400)) { writeRegisterSNES(adr, val); return true; }
		if ((adr >= 0x3000) && (adr < 0x3800))
		{
			if (siwp & (1 << ((adr >> 8) & 7))) iram[adr & 0x7ff] = val;
			return true;
		}
		if ((adr >= 0x6000) && (adr < 0x8000))
		{
			const unsigned int offset = ((bmaps & 0x1f) << 13) | (adr & 0x1fff);
			if (bwramWritable(offset)) bwramWrite(offset, val);
			return true;
		}
		return adr >= 0x8000; // ROM
	}
	if (bank >= 0xc0) return true; // ROM
	if (bank < 0x50)
	{
		const unsigned int offset = ((bank & 0x0f) << 16) | adr;
		if (bwramWritable(offset)) bwramWrite(offset, val);
		return true;
	}
	return bank < 0x7e;
}

unsigned char sa1::readRegisterSNES(unsigned short int adr, unsigned char openBus)
{
	switch (adr)
	{
		case 0x2300: // SFR: status of the SNES CPU side
			return (unsigned char)((sfrIrq ? 0x80 : 0) | (snesIvsw ? 0x40 : 0) | (sfrChdma ? 0x20 : 0) | (snesNvsw ? 0x10 : 0) | cmeg);
		case 0x230e: // VC: version code
			return 0x23;
	}
	return openBus;
}

void sa1::writeRegisterSNES(unsigned short int adr, unsigned char val)
{
	switch (adr)
	{
		case 0x2200: // CCNT: SA-1 control
		{
			const bool wasReset = resb;
			if (val & 0x80) cfrIrq = true;
			rdyb = (val & 0x40) != 0;
			resb = (val & 0x20) != 0;
			smeg = val & 0x0f;
			if (wasReset && !resb)
			{
				// the SA-1 starts from its reset vector (CRV), bank 00
				core->powerOn();
				fetchingResetVector = true;
				core->reset();
				fetchingResetVector = false;
				coreStopped = false;
			}
			if (val & 0x10)
			{
				cfrNmi = true;
				if (cieNmi) core->triggerNMI();
			}
			updateSA1Irq();
			break;
		}
		case 0x2201: // SIE: interrupts to the SNES CPU enabled
			sieIrq = (val & 0x80) != 0;
			sieChdma = (val & 0x20) != 0;
			break;
		case 0x2202: // SIC: interrupts to the SNES CPU cleared
			if (val & 0x80) sfrIrq = false;
			if (val & 0x20) sfrChdma = false;
			break;
		case 0x2203: crv = (crv & 0xff00) | val; break;
		case 0x2204: crv = (unsigned short int)((crv & 0x00ff) | (val << 8)); break;
		case 0x2205: cnv = (cnv & 0xff00) | val; break;
		case 0x2206: cnv = (unsigned short int)((cnv & 0x00ff) | (val << 8)); break;
		case 0x2207: civ = (civ & 0xff00) | val; break;
		case 0x2208: civ = (unsigned short int)((civ & 0x00ff) | (val << 8)); break;
		case 0x2220: case 0x2221: case 0x2222: case 0x2223: // CXB-FXB: Super MMC ROM blocks
			mmcBank[adr - 0x2220] = val & 0x87;
			break;
		case 0x2224: bmaps = val & 0x1f; break;			// BMAPS: SNES BW-RAM block
		case 0x2226: sbwe = (val & 0x80) != 0; break;	// SBWE: SNES BW-RAM write enable
		case 0x2228: bwpa = val & 0x0f; break;			// BWPA: BW-RAM write protected area
		case 0x2229: siwp = val; break;					// SIWP: SNES I-RAM write enable
		default:
			if ((adr >= 0x2231) && (adr <= 0x2237)) writeSharedDMARegister(adr, val);
			break;
	}
}

//
// SA-1 CPU side
//

unsigned char sa1::read8(unsigned int address)
{
	address &= 0xffffff;
	const unsigned char bank = (unsigned char)(address >> 16);
	const unsigned short int adr = address & 0xffff;
	unsigned char v = sa1OpenBus;

	if ((bank & 0x40) == 0)
	{
		if (adr < 0x0800) v = iram[adr];
		else if ((adr >= 0x2200) && (adr < 0x2400)) v = readRegisterSA1(adr);
		else if ((adr >= 0x3000) && (adr < 0x3800)) v = iram[adr & 0x7ff];
		else if ((adr >= 0x6000) && (adr < 0x8000))
		{
			extraClocks += 2;
			if (bmap & 0x80) v = bitmapRead(((bmap & 0x7f) << 13) | (adr & 0x1fff));
			else v = bwramRead(((bmap & 0x1f) << 13) | (adr & 0x1fff));
		}
		else if (adr >= 0x8000)
		{
			// the SA-1 has its own reset, NMI and IRQ vectors
			if (bank == 0)
			{
				if (fetchingResetVector && ((adr & 0xfffe) == 0xfffc)) v = (adr & 1) ? (unsigned char)(crv >> 8) : (unsigned char)crv;
				else if ((adr & 0xfffe) == 0xffea) v = (adr & 1) ? (unsigned char)(cnv >> 8) : (unsigned char)cnv;
				else if ((adr & 0xfffe) == 0xffee) v = (adr & 1) ? (unsigned char)(civ >> 8) : (unsigned char)civ;
				else v = romRead(address);
			}
			else v = romRead(address);
		}
	}
	else if (bank >= 0xc0) v = romRead(address);
	else if (bank < 0x50) { extraClocks += 2; v = bwramRead(((bank & 0x0f) << 16) | adr); }
	else if ((bank >= 0x60) && (bank < 0x70)) { extraClocks += 2; v = bitmapRead(((bank & 0x0f) << 16) | adr); }

	sa1OpenBus = v;
	return v;
}

void sa1::write8(unsigned int address, unsigned char val)
{
	address &= 0xffffff;
	const unsigned char bank = (unsigned char)(address >> 16);
	const unsigned short int adr = address & 0xffff;
	sa1OpenBus = val;

	if ((bank & 0x40) == 0)
	{
		if ((adr < 0x0800) || ((adr >= 0x3000) && (adr < 0x3800)))
		{
			if (ciwp & (1 << ((adr >> 8) & 7))) iram[adr & 0x7ff] = val;
		}
		else if ((adr >= 0x2200) && (adr < 0x2400)) writeRegisterSA1(adr, val);
		else if ((adr >= 0x6000) && (adr < 0x8000))
		{
			extraClocks += 2;
			if (bmap & 0x80) bitmapWrite(((bmap & 0x7f) << 13) | (adr & 0x1fff), val);
			else
			{
				const unsigned int offset = ((bmap & 0x1f) << 13) | (adr & 0x1fff);
				if (bwramWritable(offset)) bwramWrite(offset, val);
			}
		}
	}
	else if ((bank >= 0x40) && (bank < 0x50))
	{
		extraClocks += 2;
		const unsigned int offset = ((bank & 0x0f) << 16) | adr;
		if (bwramWritable(offset)) bwramWrite(offset, val);
	}
	else if ((bank >= 0x60) && (bank < 0x70))
	{
		extraClocks += 2;
		bitmapWrite(((bank & 0x0f) << 16) | adr, val);
	}
}

unsigned int sa1::variableBits() const
{
	unsigned int data = peek(vda) | (peek(vda + 1) << 8) | (peek(vda + 2) << 16);
	return (data >> vbit) & 0xffff;
}

unsigned char sa1::readRegisterSA1(unsigned short int adr)
{
	switch (adr)
	{
		case 0x2301: // CFR: status of the SA-1 side
			return (unsigned char)((cfrIrq ? 0x80 : 0) | (cfrTimer ? 0x40 : 0) | (cfrDma ? 0x20 : 0) | (cfrNmi ? 0x10 : 0) | smeg);
		case 0x2302: // HCR: the timer is latched by reading the low byte of H
			hcr = (unsigned short int)(timerH >> 2);
			vcr = (unsigned short int)timerV;
			return (unsigned char)hcr;
		case 0x2303: return (unsigned char)(hcr >> 8);
		case 0x2304: return (unsigned char)vcr;
		case 0x2305: return (unsigned char)(vcr >> 8);
		case 0x2306: case 0x2307: case 0x2308: case 0x2309: case 0x230a: // MR: arithmetic result
			return (unsigned char)(mr >> ((adr - 0x2306) * 8));
		case 0x230b: return mathOverflow ? 0x80 : 0x00; // OF
		case 0x230c: return (unsigned char)variableBits(); // VDP
		case 0x230d:
		{
			const unsigned char v = (unsigned char)(variableBits() >> 8);
			if (vbAutoIncrement)
			{
				vbit += vbLength;
				vda = (vda + (vbit >> 3)) & 0xffffff;
				vbit &= 7;
			}
			return v;
		}
		case 0x230e: return 0x23; // VC
	}
	return sa1OpenBus;
}

void sa1::writeRegisterSA1(unsigned short int adr, unsigned char val)
{
	switch (adr)
	{
		case 0x2209: // SCNT: SNES CPU control
			if (val & 0x80) sfrIrq = true;
			snesIvsw = (val & 0x40) != 0;
			snesNvsw = (val & 0x10) != 0;
			cmeg = val & 0x0f;
			break;
		case 0x220a: // CIE: interrupts to the SA-1 enabled
			cieIrq = (val & 0x80) != 0;
			cieTimer = (val & 0x40) != 0;
			cieDma = (val & 0x20) != 0;
			cieNmi = (val & 0x10) != 0;
			updateSA1Irq();
			break;
		case 0x220b: // CIC: interrupts to the SA-1 cleared
			if (val & 0x80) cfrIrq = false;
			if (val & 0x40) cfrTimer = false;
			if (val & 0x20) cfrDma = false;
			if (val & 0x10) cfrNmi = false;
			updateSA1Irq();
			break;
		case 0x220c: snv = (snv & 0xff00) | val; break;
		case 0x220d: snv = (unsigned short int)((snv & 0x00ff) | (val << 8)); break;
		case 0x220e: siv = (siv & 0xff00) | val; break;
		case 0x220f: siv = (unsigned short int)((siv & 0x00ff) | (val << 8)); break;
		case 0x2210: // TMC: timer mode
			timerLinear = (val & 0x80) != 0;
			timerVEn = (val & 0x02) != 0;
			timerHEn = (val & 0x01) != 0;
			break;
		case 0x2211: timerH = 0; timerV = 0; break; // CTR: timer restart
		case 0x2212: hcnt = (hcnt & 0x100) | val; break;
		case 0x2213: hcnt = (unsigned short int)((hcnt & 0xff) | ((val & 1) << 8)); break;
		case 0x2214: vcnt = (vcnt & 0x100) | val; break;
		case 0x2215: vcnt = (unsigned short int)((vcnt & 0xff) | ((val & 1) << 8)); break;
		case 0x2225: bmap = val; break;					// BMAP: SA-1 BW-RAM block (bit 7: bitmap)
		case 0x2227: cbwe = (val & 0x80) != 0; break;	// CBWE: SA-1 BW-RAM write enable
		case 0x222a: ciwp = val; break;					// CIWP: SA-1 I-RAM write enable
		case 0x2230: // DCNT: DMA control
			dmaEnable = (val & 0x80) != 0;
			dmaCharConv = (val & 0x20) != 0;
			dmaCharConvType1 = (val & 0x10) != 0;
			dmaDestBwram = (val & 0x04) != 0;
			dmaSource = val & 0x03;
			if (!dmaEnable) cc2Line = 0;
			break;
		case 0x223f: bitmap2bpp = (val & 0x80) != 0; break; // BBF
		case 0x2250: // MCNT: arithmetic mode
			mathDivide = (val & 0x01) != 0;
			mathCumulative = (val & 0x02) != 0;
			if (mathCumulative) mr = 0;
			break;
		case 0x2251: ma = (ma & 0xff00) | val; break;
		case 0x2252: ma = (unsigned short int)((ma & 0x00ff) | (val << 8)); break;
		case 0x2253: mb = (mb & 0xff00) | val; break;
		case 0x2254: // the operation starts when MB high is written
		{
			mb = (unsigned short int)((mb & 0x00ff) | (val << 8));
			if (!mathCumulative)
			{
				if (!mathDivide)
				{
					mr = (unsigned int)((int)(short int)ma * (int)(short int)mb);
					mb = 0;
				}
				else
				{
					if (mb == 0) mr = 0;
					else
					{
						// signed dividend, unsigned divisor; the remainder is always positive
						const int dividend = (short int)ma;
						const int divisor = mb;
						const int remainder = (dividend >= 0) ? (dividend % divisor) : (((dividend % divisor) + divisor) % divisor);
						const int quotient = (dividend - remainder) / divisor;
						mr = ((unsigned long long)(remainder & 0xffff) << 16) | (unsigned int)(quotient & 0xffff);
					}
					ma = 0;
					mb = 0;
				}
			}
			else
			{
				mr += (unsigned long long)(long long)((int)(short int)ma * (int)(short int)mb);
				mathOverflow = mr >= (1ULL << 40);
				mr &= (1ULL << 40) - 1;
				mb = 0;
			}
			break;
		}
		case 0x2258: // VBD: variable length bit data length, auto increment
			vbAutoIncrement = (val & 0x80) != 0;
			vbLength = val & 0x0f;
			if (vbLength == 0) vbLength = 16;
			if (!vbAutoIncrement)
			{
				vbit += vbLength;
				vda = (vda + (vbit >> 3)) & 0xffffff;
				vbit &= 7;
			}
			break;
		case 0x2259: vda = (vda & 0xffff00) | val; break;
		case 0x225a: vda = (vda & 0xff00ff) | (val << 8); break;
		case 0x225b: vda = (vda & 0x00ffff) | (val << 16); vbit = 0; break;
		default:
			if ((adr >= 0x2231) && (adr <= 0x2239)) writeSharedDMARegister(adr, val);
			else if ((adr >= 0x2240) && (adr < 0x2250))
			{
				// BRF: a line of 8 pixels for the type 2 character conversion, converted when its last byte is written
				brf[adr & 0x0f] = val;
				if (((adr & 0x07) == 0x07) && dmaEnable && dmaCharConv && !dmaCharConvType1) dmaCC2();
			}
			break;
	}
}

// DMA registers, written by both CPUs (the SNES CPU 2231h-2237h)
void sa1::writeSharedDMARegister(unsigned short int adr, unsigned char val)
{
	switch (adr)
	{
		case 0x2231: // CDMA: character conversion parameters, end of the type 1 conversion
			cdmaDepth = (std::min)(val & 0x03, 2);
			cdmaWidth = (std::min)((val >> 2) & 0x07, 5);
			if (val & 0x80) cc1Active = false;
			break;
		case 0x2232: sda = (sda & 0xffff00) | val; break;
		case 0x2233: sda = (sda & 0xff00ff) | (val << 8); break;
		case 0x2234: sda = (sda & 0x00ffff) | (val << 16); break;
		case 0x2235: dda = (dda & 0xffff00) | val; break;
		case 0x2236: // the DMA to I-RAM, and the type 1 character conversion, start here
			dda = (dda & 0xff00ff) | (val << 8);
			if (dmaEnable)
			{
				if (!dmaCharConv && !dmaDestBwram) dmaNormal();
				else if (dmaCharConv && dmaCharConvType1)
				{
					// the SNES CPU is told (character conversion IRQ), then reads the tiles with its DMA from BW-RAM
					cc1Active = true;
					sfrChdma = true;
				}
			}
			break;
		case 0x2237: // the DMA to BW-RAM starts here
			dda = (dda & 0x00ffff) | (val << 16);
			if (dmaEnable && !dmaCharConv && dmaDestBwram) dmaNormal();
			break;
		case 0x2238: dtc = (dtc & 0xff00) | val; break;
		case 0x2239: dtc = (unsigned short int)((dtc & 0x00ff) | (val << 8)); break;
	}
}

void sa1::updateSA1Irq()
{
	if (core) core->setCartridgeIRQ((cfrIrq && cieIrq) || (cfrTimer && cieTimer) || (cfrDma && cieDma));
}

//
// DMA
//

// ROM/BW-RAM/I-RAM to I-RAM/BW-RAM, DTC bytes
void sa1::dmaNormal()
{
	const bool fromBwram = (dmaSource == 1);
	const bool fromIram = (dmaSource == 2);
	// BW-RAM to BW-RAM and I-RAM to I-RAM are not possible
	if (!((fromBwram && dmaDestBwram) || (fromIram && !dmaDestBwram) || (dmaSource == 3)))
	{
		const unsigned int count = dtc;
		for (unsigned int i = 0; i < count; i++)
		{
			unsigned char d;
			if (fromBwram) d = bwramRead(sda & 0xfffff);
			else if (fromIram) d = iram[sda & 0x7ff];
			else d = romRead(sda);
			if (dmaDestBwram) bwramWrite(dda & 0xfffff, d);
			else iram[dda & 0x7ff] = d;
			sda = (sda + 1) & 0xffffff;
			dda = (dda + 1) & 0xffffff;
		}
		// one SA-1 cycle per byte, two when the BW-RAM is involved
		extraClocks += (int)count * ((fromBwram || dmaDestBwram) ? 4 : 2);
		dtc = 0;
	}
	cfrDma = true;
	updateSA1Irq();
}

// type 2 character conversion: the line of 8 pixels (one byte each) in BRF becomes a line of a SNES tile in I-RAM.
// Two tiles are filled in turn, lines 0-7 and 8-15
void sa1::dmaCC2()
{
	const unsigned char* line = &brf[(cc2Line & 1) << 3];
	const int bpp = 2 << (2 - cdmaDepth);
	unsigned int address = dda & 0x07ff;
	address &= ~((1u << (7 - cdmaDepth)) - 1);
	address += (cc2Line & 8) * bpp;
	address += (cc2Line & 7) * 2;

	for (int plane = 0; plane < bpp; plane++)
	{
		unsigned char out = 0;
		for (int bit = 0; bit < 8; bit++) out |= ((line[bit] >> plane) & 1) << (7 - bit);
		iram[(address + ((plane & 6) << 3) + (plane & 1)) & 0x7ff] = out;
	}
	cc2Line = (cc2Line + 1) & 15;
}

// type 1 character conversion: the SNES CPU (its DMA) reads the BW-RAM from SDA, and gets SNES tiles. The bitmap is
// (1 << cdmaWidth) tiles wide; when a tile starts, it is converted to the I-RAM buffer at DDA, then read from there
unsigned char sa1::dmaCC1Read(unsigned int bwramOffset)
{
	const unsigned int charMask = (1u << (6 - cdmaDepth)) - 1;
	const unsigned int bwMask = bwramSize ? (bwramSize - 1) : 0;

	if ((bwramOffset & charMask) == 0)
	{
		const unsigned int bpp = 2u << (2 - cdmaDepth);
		const unsigned int bytesPerLine = (8u << cdmaWidth) >> cdmaDepth;
		const unsigned int tile = ((bwramOffset - sda) & bwMask) >> (6 - cdmaDepth);
		const unsigned int ty = tile >> cdmaWidth;
		const unsigned int tx = tile & ((1u << cdmaWidth) - 1);
		unsigned int bwAddress = sda + ty * 8 * bytesPerLine + tx * bpp;

		for (unsigned int y = 0; y < 8; y++)
		{
			unsigned long long data = 0;
			for (unsigned int b = 0; b < bpp; b++) data |= (unsigned long long)bwramRead((bwAddress + b) & bwMask) << (b * 8);
			bwAddress += bytesPerLine;

			unsigned char out[8] = {};
			for (int x = 0; x < 8; x++)
			{
				for (unsigned int plane = 0; plane < bpp; plane++)
				{
					out[plane] |= (unsigned char)((data & 1) << (7 - x));
					data >>= 1;
				}
			}
			for (unsigned int plane = 0; plane < bpp; plane++)
			{
				const unsigned int p = dda + (y << 1) + ((plane & 6) << 3) + (plane & 1);
				iram[p & 0x7ff] = out[plane];
			}
		}
	}
	return iram[(dda + (bwramOffset & charMask)) & 0x7ff];
}

//
// timer and execution
//

// the H/V timer counts master clocks (H, 4 per dot: 1364 per line) and lines, as the PPU; in linear mode it is a
// 20 bit counter (H 11 bits, V 9 bits). The IRQ comes at H=HCNT, at V=VCNT (H=0), or at both
void sa1::advanceTimer(int masterClocks)
{
	const int lineLength = timerLinear ? 2048 : 1364;
	const int lines = timerLinear ? 512 : (pal ? 312 : 262);

	if (!timerHEn && !timerVEn)
	{
		const long long pos = (long long)timerV * lineLength + timerH + masterClocks;
		timerH = (int)(pos % lineLength);
		timerV = (int)((pos / lineLength) % lines);
		return;
	}

	const int hTarget = hcnt << 2;
	bool hit = false;
	while (masterClocks > 0)
	{
		const int step = (std::min)(masterClocks, lineLength - timerH);
		const int oldH = timerH;
		masterClocks -= step;
		timerH += step;

		// positions oldH+1 .. timerH of the current line
		if (timerHEn && (hTarget > oldH) && (hTarget <= timerH) && (hTarget < lineLength) && (!timerVEn || (timerV == vcnt))) hit = true;
		if (timerH >= lineLength)
		{
			// position 0 of the next line
			timerH = 0;
			timerV = (timerV + 1) % lines;
			if (timerHEn && timerVEn) { if ((hTarget == 0) && (timerV == vcnt)) hit = true; }
			else if (timerHEn) { if (hTarget == 0) hit = true; }
			else if (timerV == vcnt) hit = true;
		}
	}
	if (hit)
	{
		cfrTimer = true;
		updateSA1Irq();
	}
}

void sa1::runUntil(long long now)
{
	if (!core) return;
	while (clock < now)
	{
		// held in reset or waiting (CCNT), or waiting for an interrupt (WAI): nothing to execute until "now"
		if (resb || rdyb || coreStopped || core->isWaitingForInterrupt())
		{
			const int clocks = (int)(now - clock);
			clock = now;
			advanceTimer(clocks);
			continue; // the timer may have woken it up: the next run executes
		}

		extraClocks = 0;
		const int cycles = core->stepOne();
		if (cycles < 0)
		{
			coreStopped = true;
			continue;
		}
		const int clocks = cycles * 2 + extraClocks;
		clock += clocks;
		advanceTimer(clocks);
	}
}

void sa1::serialize(stateSerializer& s)
{
	core->serialize(s);
	s.io(coreStopped);
	s.ioBytes(iram, sizeof(iram));
	s.io(sa1OpenBus);

	s.io(resb); s.io(rdyb); s.io(smeg);
	s.io(sieIrq); s.io(sieChdma); s.io(sfrIrq); s.io(sfrChdma);
	s.io(snesIvsw); s.io(snesNvsw); s.io(cmeg);
	s.io(crv); s.io(cnv); s.io(civ); s.io(snv); s.io(siv);
	s.io(cieIrq); s.io(cieTimer); s.io(cieDma); s.io(cieNmi);
	s.io(cfrIrq); s.io(cfrTimer); s.io(cfrDma); s.io(cfrNmi);

	s.io(mmcBank); s.io(bmaps); s.io(bmap); s.io(sbwe); s.io(cbwe); s.io(bwpa); s.io(siwp); s.io(ciwp); s.io(bitmap2bpp);

	s.io(timerLinear); s.io(timerHEn); s.io(timerVEn); s.io(hcnt); s.io(vcnt);
	s.io(timerH); s.io(timerV); s.io(hcr); s.io(vcr);

	s.io(mathDivide); s.io(mathCumulative); s.io(ma); s.io(mb); s.io(mr); s.io(mathOverflow);
	s.io(vbAutoIncrement); s.io(vbLength); s.io(vda); s.io(vbit);

	s.io(dmaEnable); s.io(dmaCharConv); s.io(dmaCharConvType1); s.io(dmaDestBwram); s.io(dmaSource);
	s.io(cdmaDepth); s.io(cdmaWidth); s.io(sda); s.io(dda); s.io(dtc); s.io(brf); s.io(cc2Line); s.io(cc1Active);

	updateSA1Irq();
}
