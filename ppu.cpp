
/* PPU - surFami */

#include "ppu.h"
#include "mmu.h"
#include "cpu5a22.h"

ppu::ppu()
{
	screenFramebuffer = new unsigned char[ppuResolutionX * ppuResolutionY * 4];
	screenFramebufferHires = new unsigned char[ppuResolutionX*2 * ppuResolutionY*2 * 4];
	displayFramebufferHires = new unsigned char[ppuResolutionX * 2 * ppuResolutionY * 2 * 4];
	vramViewerBitmap = new unsigned char[vramViewerXsize * vramViewerYsize * 4];

	powerOn();

	brightnessLookup = new unsigned char[256 * 16];
	for (unsigned int col = 0;col <256;col++)
	{
		for (unsigned int level = 0;level < 16;level++)
		{
			int val;
			val = col;
			val *= level;
			val >>= 4;
			brightnessLookup[(col * 16) + level] = (unsigned char)val;
		}
	}
}

// state at power on: everything cleared (also used when a new ROM is loaded)
void ppu::powerOn()
{
	setStandard(0);
	timerIRQCountdown = 0;

	memset(vram, 0, sizeof(vram));
	memset(cgram, 0, sizeof(cgram));
	memset(palarrLookup, 0, sizeof(palarrLookup));
	cgramIdx = 0;
	memset(OAM, 0, sizeof(OAM));
	OAMAddr = 0;
	OAMAddrSave = 0;
	OAM_Lsb = 0;
	oamPriRot = false;

	vmainVRAMAddrIncrMode = 0;
	vramAddressLower = 0;
	vramAddressUpper = 0;
	vramReadLatch = 0;

	bgMode = 0;
	bgTileBaseAddress = 0;
	mainScreenDesignation = 0;
	subScreenDesignation = 0;
	iniDisp = 0x80;	// forced blank at power on: the VRAM/CGRAM/OAM can be written until a game turns the display on (Niether Portal fills its mode 7 characters without ever writing $2100)
	obSel = 0;
	screenDisabled = 0;
	cgwSel = 0;
	cgaddsub = 0;
	setini = 0;
	mosaicReg = 0;
	mosaicStartLine = 1;
	memset(coldataColor, 0, sizeof(coldataColor));

	for (int bg = 0;bg < 4;bg++)
	{
		bgTileMapBaseAddress[bg] = 0;
		bgScrollX[bg] = 0;
		bgScrollY[bg] = 0;
		isBgActive[bg] = true;
	}
	BGSCROLL_L1 = 0;
	BGSCROLL_L2 = 0;

	memset(m7matrix, 0, sizeof(m7matrix));
	m7prev = 0;
	m7largeField = false;
	m7charFill = false;
	m7xFlip = false;
	m7yFlip = false;
	m7extBg = false;
	m7startX = 0;
	m7startY = 0;

	memset(windowxpos, 0, sizeof(windowxpos));
	windowTMW = 0;
	windowTSW = 0;
	w12sel = 0;
	w34sel = 0;
	wobjsel = 0;
	wbglog = 0;
	wobjlog = 0;

	scanline = 0;
	vblankStartScanline = 225;
	visibleLines = 224;
	hClock = 0;
	hdmaStartedForThisLine = false;
	lineRenderedForThisLine = false;
	writeBreakpoint = false;
	opvctFlipFlop = false;
	openBus = 0;
	m_ppu2_open_bus = 0;
	m_stat78 = 0;
	stat77RangeOver = false;
	stat77TimeOver = false;

	// rendering buffers
	memset(bgColorAppo, 0, sizeof(bgColorAppo));
	memset(bgPriorityAppo, 0, sizeof(bgPriorityAppo));
	memset(bgIsTransparentAppo, 0, sizeof(bgIsTransparentAppo));
	memset(objColorAppo, 0, sizeof(objColorAppo));
	memset(objPriorityAppo, 0, sizeof(objPriorityAppo));
	memset(objIsTransparentAppo, 0, sizeof(objIsTransparentAppo));
	memset(objPaletteAppo, 0, sizeof(objPaletteAppo));
	memset(bgColorAppoHires, 0, sizeof(bgColorAppoHires));
	memset(bgPriorityAppoHires, 0, sizeof(bgPriorityAppoHires));
	memset(bgIsTransparentAppoHires, 0, sizeof(bgIsTransparentAppoHires));
	memset(objColorAppoHires, 0, sizeof(objColorAppoHires));
	memset(objPriorityAppoHires, 0, sizeof(objPriorityAppoHires));
	memset(objIsTransparentAppoHires, 0, sizeof(objIsTransparentAppoHires));

	memset(screenFramebuffer, 0, ppuResolutionX * ppuResolutionY * 4);
	memset(screenFramebufferHires, 0, ppuResolutionX * 2 * ppuResolutionY * 2 * 4);
	memset(displayFramebufferHires, 0, ppuResolutionX * 2 * ppuResolutionY * 2 * 4);
	memset(vramViewerBitmap, 0, vramViewerXsize * vramViewerYsize * 4);
}

void ppu::serialize(stateSerializer& s)
{
	// memories
	s.io(vram);
	s.io(cgram);
	s.io(palarrLookup);
	s.io(cgramIdx);
	s.io(OAM);
	s.io(OAMAddr);
	s.io(OAMAddrSave);
	s.io(OAM_Lsb);
	s.io(oamPriRot);

	s.io(vmainVRAMAddrIncrMode);
	s.io(vramAddressLower);
	s.io(vramAddressUpper);
	s.io(vramReadLatch);

	// registers
	s.io(bgMode);
	s.io(bgTileBaseAddress);
	s.io(mainScreenDesignation);
	s.io(subScreenDesignation);
	s.io(iniDisp);
	s.io(obSel);
	s.io(screenDisabled);
	s.io(cgwSel);
	s.io(cgaddsub);
	s.io(setini);
	s.io(mosaicReg);
	s.io(mosaicStartLine);
	s.io(coldataColor);

	s.io(bgTileMapBaseAddress);
	s.io(bgScrollX);
	s.io(bgScrollY);
	s.io(BGSCROLL_L1);
	s.io(BGSCROLL_L2);

	s.io(m7matrix);
	s.io(m7prev);
	s.io(m7largeField);
	s.io(m7charFill);
	s.io(m7xFlip);
	s.io(m7yFlip);
	s.io(m7extBg);
	s.io(m7startX);
	s.io(m7startY);

	s.io(windowxpos);
	s.io(windowTMW);
	s.io(windowTSW);
	s.io(w12sel);
	s.io(w34sel);
	s.io(wobjsel);
	s.io(wbglog);
	s.io(wobjlog);

	// timing and latches
	s.io(scanline);
	s.io(vblankStartScanline);
	s.io(visibleLines);
	// in units of 6 master clocks, as in the states saved before the PPU counted master clocks (states are saved at
	// the start of a frame: what is lost is less than 6 master clocks, the same when the GUI and the test runner load it)
	{
		unsigned int hUnits = hClock / 6;
		s.io(hUnits);
		if (s.loading) { hClock = hUnits * 6; timerIRQCountdown = 0; }
	}
	s.io(hdmaStartedForThisLine);
	s.io(opvctFlipFlop);
	s.io(openBus);
	s.io(m_ppu2_open_bus);
	s.io(m_stat78);
	s.io(stat77RangeOver);
	s.io(stat77TimeOver);
}

std::string ppu::getStateSummary()
{
	char buf[1024];
	std::string s;
	snprintf(buf, sizeof(buf), "INIDISP=%02x BGMODE=%02x (mode %d) SETINI=%02x OBSEL=%02x MOSAIC=%02x\n", iniDisp, bgMode, bgMode & 7, setini, obSel, mosaicReg);
	s += buf;
	snprintf(buf, sizeof(buf), "TM=%02x TS=%02x TMW=%02x TSW=%02x W12SEL=%02x W34SEL=%02x WOBJSEL=%02x WBGLOG=%02x WOBJLOG=%02x W1=%d-%d W2=%d-%d\n",
		mainScreenDesignation, subScreenDesignation, windowTMW, windowTSW, w12sel, w34sel, wobjsel, wbglog, wobjlog,
		windowxpos[0][0], windowxpos[0][1], windowxpos[1][0], windowxpos[1][1]);
	s += buf;
	snprintf(buf, sizeof(buf), "CGWSEL=%02x CGADSUB=%02x COLDATA=%02x,%02x,%02x BG12NBA/34NBA=%04x\n", cgwSel, cgaddsub, coldataColor[0], coldataColor[1], coldataColor[2], bgTileBaseAddress);
	s += buf;
	for (int bg = 0;bg < 4;bg++)
	{
		snprintf(buf, sizeof(buf), "BG%d SC=%02x (map %04x, size %d) chars %04x scroll %d,%d %s\n", bg + 1, bgTileMapBaseAddress[bg],
			((bgTileMapBaseAddress[bg] >> 2) << 10) & 0x7fff, bgTileMapBaseAddress[bg] & 3, ((bgTileBaseAddress >> (4 * bg)) & 0x0f) * 0x1000,
			bgScrollX[bg] & 0x3ff, bgScrollY[bg] & 0x3ff, isBgActive[bg] ? "" : "(hidden by the user)");
		s += buf;
	}
	return s;
}

void ppu::writeM7HOFS(unsigned char val)
{
	m7matrix[6] = ((val << 8) | m7prev) & 0x1fff;
	m7prev = val;
}

void ppu::writeM7VOFS(unsigned char val)
{
	m7matrix[7] = ((val << 8) | m7prev) & 0x1fff;
	m7prev = val;
}

void ppu::writeM7Matrix(int mtxparm, unsigned char val)
{
	if (mtxparm < 4)
	{
		m7matrix[mtxparm] = (signed short int)((val << 8) | m7prev);
	}
	else
	{
		m7matrix[mtxparm] = ((val << 8) | m7prev) & 0x1fff;
	}

	m7prev = val;
}

void ppu::writeM7SEL(unsigned char val)
{
	/*
		211Ah - M7SEL - Rotation/Scaling Mode Settings (W)
		7-6   Screen Over (see below)
		5-2   Not used
		1     Screen V-Flip (0=Normal, 1=Flipped)     ;\flip 256x256 "screen"
		0     Screen H-Flip (0=Normal, 1=Flipped)     ;/

		Screen Over (when exceeding the 128x128 tile BG Map size):
		0=Wrap within 128x128 tile area
		1=Wrap within 128x128 tile area (same as 0)
		2=Outside 128x128 tile area is Transparent
		3=Outside 128x128 tile area is filled by Tile 00h
	*/

	m7largeField = val & 0x80;
	m7charFill = val & 0x40;
	m7yFlip = val & 0x2;
	m7xFlip = val & 0x1;
}

void ppu::writeSubscreenFixedColor(unsigned char val)
{
	bool r = ((val >> 5) & 1) == 1;
	bool g = ((val >> 6) & 1) == 1;
	bool b = ((val >> 7) & 1) == 1;
	/*unsigned char intensity = val & 0b11111;
	if (r) coldataColor = (coldataColor & 0b11111'11111'00000'1) | (intensity << 1);
	if (g) coldataColor = (coldataColor & 0b11111'00000'11111'1) | (intensity << 6);
	if (b) coldataColor = (coldataColor & 0b00000'11111'11111'1) | (intensity << 11);*/

	if (r) coldataColor[0] = (val & 0x1f)<<3;
	if (g) coldataColor[1] = (val & 0x1f)<<3;
	if (b) coldataColor[2] = (val & 0x1f)<<3;
}

void ppu::writeBgScrollX(int bgId,unsigned char val)
{
	bgScrollX[bgId] = (val << 8) | (BGSCROLL_L1 & ~7) | ((bgScrollX[bgId] >> 8) & 7);
	BGSCROLL_L1 = val;
}

void ppu::writeBgScrollY(int bgId, unsigned char val)
{
	bgScrollY[bgId] = (val << 8) | BGSCROLL_L1;
	BGSCROLL_L1 = val;
}

unsigned char ppu::cgramRead(unsigned short int offset)
{
	unsigned char res;
	offset &= 0x1ff;

	res = cgram[offset];

	if (offset & 0x01)
	{
		res &= 0x7f;
	}

	return res;
}

void ppu::writeOAM(unsigned char val)
{
	unsigned char latch_bit = OAMAddr & 1;
	unsigned short int address = OAMAddr;
	OAMAddr = (OAMAddr + 1) & 0x03ff;
	
	if (latch_bit == 0)
	{
		OAM_Lsb = val;
	}
	if (address & 0x0200)
	{
		// the high table is 32 bytes, mirrored in 220-3FF (the 2.68 MHz Demo writes it at the word address 110)
		OAM[0x200 | (address & 0x1f)] = val;
	}
	else if (latch_bit == 1)
	{
		OAM[(address & ~1) + 1] = val;
		OAM[(address & ~1)] = OAM_Lsb;
	}
}

// applies the VMAIN address translation (bits 2-3) to a VRAM word address
unsigned short int ppu::translateVramAddress(unsigned short int adr)
{
	unsigned char _v_trans = (vmainVRAMAddrIncrMode & 0b1100) >> 2;
	unsigned short int _t_st, _t_off, _t_in;

	switch (_v_trans)
	{ 
		//	PPU - Apply address translation if necessary (leftshift thrice lower 8, 9 or 10 bits)
		case 0b00:
			break;
		case 0b01:		//	8 bit, aaaaaaaYYYxxxxx becomes aaaaaaaxxxxxYYY
			_t_st = (adr & 0b1111111100000000);
			_t_off = (adr & 0b11100000) >> 5;
			_t_in = (adr & 0b11111) << 3;
			adr = _t_st | _t_off | _t_in;
			break;
		case 0b10:		//	9 bit, aaaaaaYYYxxxxxP becomes aaaaaaxxxxxPYYY
			_t_st = (adr & 0b1111111000000000);
			_t_off = (adr & 0b111000000) >> 6;
			_t_in = (adr & 0b111111) << 3;
			adr = _t_st | _t_off | _t_in;
			break;
		case 0b11:		//	10 bit, aaaaaYYYxxxxxPP becomes aaaaaxxxxxPPYYY
			_t_st = (adr & 0b1111110000000000);
			_t_off = (adr & 0b1110000000) >> 7;
			_t_in = (adr & 0b1111111) << 3;
			adr = _t_st | _t_off | _t_in;
			break;
	}

	return adr;
}

unsigned char ppu::vmDataRead(unsigned int port)
{
	//	PPU - VMDATALREAD/VMDATAHREAD - VRAM Data Read (R)
	// reads return the prefetch latch; the read selected by VMAIN bit 7 reloads the latch from the current address
	// and then increments the address (so after setting the address, the first read is a dummy one)

	const unsigned char result = (port == 0x2139) ? (vramReadLatch & 0xff) : (vramReadLatch >> 8);

	const unsigned char _v_hi_lo = vmainVRAMAddrIncrMode >> 7;
	if ((port == 0x2139 && !_v_hi_lo) || (port == 0x213a && _v_hi_lo))
	{
		unsigned short int _t = (vramAddressUpper << 8) | vramAddressLower;
		vramReadLatch = vram[translateVramAddress(_t) & 0x7fff];

		const unsigned short int increments[] = { 1, 32, 128, 128 };
		_t += increments[vmainVRAMAddrIncrMode & 0b11];
		vramAddressLower = _t & 0xff;
		vramAddressUpper = _t >> 8;
	}

	return result;
}

void ppu::setPalarrColor(int idx)
{
	unsigned int palcol = (((int)(cgram[idx + 1] & 0x7f)) << 8) | cgram[idx];
	int red = palcol & 0x1f; red <<= 3;
	int green = (palcol >> 5) & 0x1f; green <<= 3;
	int blue = (palcol >> 10) & 0x1f; blue <<= 3;

	idx >>= 1;
	palarrLookup[(idx * 3) + 0] = (unsigned char)red;
	palarrLookup[(idx * 3) + 1] = (unsigned char)green;
	palarrLookup[(idx * 3) + 2] = (unsigned char)blue;
}

void ppu::writeRegister(int reg, unsigned char val)
{
	if (reg == 0x2121)
	{
		// Register $2121 : Address for accessing CGRAM(1b / W)
		cgramIdx = ((int)val) * 2;
	}
	else if (reg == 0x2123)
	{
		w12sel = val;
	}
	else if (reg == 0x2124)
	{
		w34sel = val;
	}
	else if (reg == 0x2125)
	{
		wobjsel = val;
	}
	else if (reg == 0x2126)
	{
		windowxpos[0][0] = val;
	}
	else if (reg == 0x2127)
	{
		windowxpos[0][1] = val;
	}
	else if (reg == 0x2128)
	{
		windowxpos[1][0] = val;
	}
	else if (reg == 0x2129)
	{
		windowxpos[1][1] = val;
	}
	else if (reg == 0x212a)
	{
		// WBGLOG - window 1/2 mask logic for BG1-BG4 (0=OR, 1=AND, 2=XOR, 3=XNOR)
		wbglog = val;
	}
	else if (reg == 0x212b)
	{
		// WOBJLOG - window 1/2 mask logic for OBJ (bits 0-1) and color window (bits 2-3)
		wobjlog = val;
	}
	else if (reg == 0x212e)
	{
		windowTMW = val;
	}
	else if (reg == 0x212f)
	{
		windowTSW = val;
	}
	else if (reg == 0x2122)
	{
		// Register $2122: Data write to CGRAM (1b/W)
		cgramIdx &= 0x1ff;
		if (cgramIdx & 0x01) val &= 0x7f;
		cgram[cgramIdx] = val;

		setPalarrColor(cgramIdx&0x1fe);

		cgramIdx += 1;
		cgramIdx &= 0x1ff;
	}
	else if (reg == 0x2105)
	{
		// 2105h - BGMODE - BG Mode and BG Character Size (W)
		// TODO
		/*
			7    BG4 Tile Size(0 = 8x8, 1 = 16x16);\(BgMode0..4: variable 8x8 or 16x16)
			6    BG3 Tile Size(0 = 8x8, 1 = 16x16); (BgMode5: 8x8 acts as 16x8)
			5    BG2 Tile Size(0 = 8x8, 1 = 16x16); (BgMode6: fixed 16x8 ? )
			4    BG1 Tile Size(0 = 8x8, 1 = 16x16); / (BgMode7: fixed 8x8)
			3    BG3 Priority in Mode 1 (0 = Normal, 1 = High)
			2 - 0  BG Screen Mode(0..7 = see below)
		*/
		
		bgMode = val;
	}
	else if (reg == 0x2115)
	{
		// 2115h - VMAIN - VRAM Address Increment Mode (W)
		vmainVRAMAddrIncrMode = val;
	}
	else if (reg == 0x2116)
	{
		// 2116h - VMADDL - VRAM Address (lower 8bit) (W)
		vramAddressLower = val;
		// writing the address prefetches the word for $2139/$213A reads
		vramReadLatch = vram[translateVramAddress((vramAddressUpper << 8) | vramAddressLower) & 0x7fff];
	}
	else if (reg == 0x2117)
	{
		// 2117h - VMADDH - VRAM Address (higher 8bit) (W)
		vramAddressUpper = val;
		vramReadLatch = vram[translateVramAddress((vramAddressUpper << 8) | vramAddressLower) & 0x7fff];
	}
	else if ((reg == 0x2118)||(reg==0x2119))
	{
		// 2118h - VMDATAL - VRAM Data Write (lower 8bit) (W)
		// 2119h - VMDATAH - VRAM Data Write (upper 8bit) (W)

		unsigned short int vramAddr = (vramAddressLower | (vramAddressUpper << 8));
		unsigned short int writeAddr = vramAddr;
		unsigned char _v_hi_lo = vmainVRAMAddrIncrMode >> 7;
		unsigned char _v_trans = (vmainVRAMAddrIncrMode & 0b1100) >> 2;

		if (_v_trans != 0)
		{
			int err = 1;
			err = 2;
		}

		switch (_v_trans) 
		{		
			//	PPU - Apply address translation if necessary (leftshift thrice lower 8, 9 or 10 bits)
			case 0b00:
				break;
			case 0b01: {		//	8 bit, aaaaaaaYYYxxxxx becomes aaaaaaaxxxxxYYY
				unsigned short int _t_st = (vramAddr & 0b1111111100000000);
				unsigned short int _t_off = (vramAddr & 0b11100000) >> 5;
				unsigned short int _t_in = (vramAddr & 0b11111) << 3;
				writeAddr = _t_st | _t_off | _t_in;
				break;
			}
			case 0b10: {		//	9 bit, aaaaaaYYYxxxxxP becomes aaaaaaxxxxxPYYY
				unsigned short int _t_st = (vramAddr & 0b1111111000000000);
				unsigned short int _t_off = (vramAddr & 0b111000000) >> 6;
				unsigned short int _t_in = (vramAddr & 0b111111) << 3;
				writeAddr = _t_st | _t_off | _t_in;
				break;
			}
			case 0b11: {		//	10 bit, aaaaaYYYxxxxxPP becomes aaaaaxxxxxPPYYY
				unsigned short int _t_st = (vramAddr & 0b1111110000000000);
				unsigned short int _t_off = (vramAddr & 0b1110000000) >> 7;
				unsigned short int _t_in = (vramAddr & 0b1111111) << 3;
				writeAddr = _t_st | _t_off | _t_in;
				break;
			}
		}

		unsigned short int adrIncrStep = 1;
		unsigned int addrIncrementStep = vmainVRAMAddrIncrMode & 0x03;
		if (addrIncrementStep != 0)
		{
			// 1 - 0   Address Increment Step(0..3 = Increment Word - Address by 1, 32, 128, 128)
			const unsigned short int increments[] = {1, 32, 128, 128};
			adrIncrStep = increments[addrIncrementStep];
		}

		if ((reg == 0x2118 && !_v_hi_lo) || (reg == 0x2119 && _v_hi_lo))
		{
			unsigned short int nextAddr = vramAddr;
			nextAddr += adrIncrStep;
			//nextAddr &= 0xffff;
			vramAddressLower = nextAddr & 0xff;
			vramAddressUpper = (nextAddr >> 8) & 0xff;
		}

		// while the PPU draws the picture (not in vblank, no forced blank) the VRAM can't be written: the write is lost,
		// the address is incremented anyway. Hook relies on it: some of its VRAM writes come after the vblank
		if (((iniDisp & 0x80) == 0) && !isVBlankActive()) return;

		if (reg == 0x2118)
		{
			vram[writeAddr & 0x7fff] = (vram[writeAddr & 0x7fff] & 0xff00) | val;
		}
		else 
		{
			vram[writeAddr & 0x7fff] = (vram[writeAddr & 0x7fff] & 0xff) | (val << 8);
		}
	}
	else if (reg == 0x210b)
	{
		// 210Bh/210Ch - BG12NBA/BG34NBA - BG Character Data Area Designation (W)
		/*
		  15-12 BG4 Tile Base Address (in 4K-word steps)
		  11-8  BG3 Tile Base Address (in 4K-word steps)
		  7-4   BG2 Tile Base Address (in 4K-word steps)
		  3-0   BG1 Tile Base Address (in 4K-word steps)
		  Ignored in Mode 7 (Base is always zero).
		*/
		bgTileBaseAddress = (bgTileBaseAddress&0xff00) | val;
	}
	else if (reg == 0x210c)
	{
		bgTileBaseAddress = (bgTileBaseAddress&0xff) | (val<<8);
	}
	else if ((reg == 0x2107)|| (reg == 0x2108)|| (reg == 0x2109)|| (reg == 0x210A))
	{
		// BGx Screen Base and Screen Size
		bgTileMapBaseAddress[reg-0x2107] = val;
	}
	else if (reg == 0x212c)
	{
		mainScreenDesignation = val;
	}
	else if (reg == 0x212d)
	{
		subScreenDesignation = val;
	}
}

int ppu::getCurrentBGMode()
{
	int screenMode = (bgMode & 0x07);
	return screenMode;
}

void ppu::getPalette(unsigned char* destArr)
{
	for (int b = 0;b < 512;b++)
	{
		destArr[b] = cgram[b];
	}
}

unsigned char ppu::getMPY(unsigned int addr)
{
	int result = m7matrix[0] * (m7matrix[1] >> 8);
	unsigned char openbus = (result >> (8 * (addr - 0x2134))) & 0xff;
	return openbus;
}

std::vector<std::string> ppu::getM7Matrix()
{
	std::vector<std::string> m7vec;

	for (int i = 0;i < 4;i++)
	{
		m7vec.push_back("m7matrix["+std::to_string(i)+"] "+std::to_string(m7matrix[i]));
	}

	return m7vec;
}

void ppu::tileViewerRenderTile2bpp(int px, int py, int tileAddr)
{
	unsigned char* pBuf;

	unsigned char grayArr[] = { 0,0x80,0xc0,0xff };

	for (int y = 0;y < 8;y++)
	{
		pBuf = &vramViewerBitmap[(px * 4) + ((py+y) * vramViewerXsize * 4)];

		int hiByte = vram[tileAddr]&0xff;
		int loByte = vram[tileAddr]>>8;

		for (int x = 7;x>=0;x--)
		{
			int curCol = ((loByte >> x) & 1) + (((hiByte >> x) & 1) * 2);
			unsigned char col = grayArr[curCol];
			*pBuf = col; pBuf++; *pBuf = col; pBuf++; *pBuf = col; pBuf++; *pBuf = col; pBuf++;
		}

		tileAddr += 1;
	}
}

void ppu::tileViewerRenderTile4bpp(int px, int py, int tileAddr)
{
	unsigned char* pBuf;
	const int numCols = 16;
	unsigned char palArr[3 * numCols];

	int colidx = (0 * numCols) * 2;

	for (int col = 0;col < numCols;col++)
	{
		unsigned int palcol = (((int)(cgram[colidx + 1] & 0x7f)) << 8) | cgram[colidx];
		int red = palcol & 0x1f; red <<= 3;
		int green = (palcol >> 5) & 0x1f; green <<= 3;
		int blue = (palcol >> 10) & 0x1f; blue <<= 3;

		palArr[(col * 3) + 0] = (unsigned char)red;
		palArr[(col * 3) + 1] = (unsigned char)green;
		palArr[(col * 3) + 2] = (unsigned char)blue;

		colidx += 2;
	}

	for (int y = 0;y < 8;y++)
	{
		pBuf = &vramViewerBitmap[(px * 4) + ((py + y) * vramViewerXsize * 4)];

		const unsigned char b_1 = vram[tileAddr] & 0xff;
		const unsigned char b_2 = vram[tileAddr] >> 8;
		const unsigned char b_3 = vram[tileAddr + 8] & 0xff;
		const unsigned char b_4 = vram[tileAddr + 8] >> 8;

		for (int x = 7;x >= 0;x--)
		{
			const unsigned short int curCol = ((b_1 >> x) & 1) +
				(2 * ((b_2 >> x) & 1)) +
				(4 * ((b_3 >> x) & 1)) +
				(8 * ((b_4 >> x) & 1));

			*pBuf = palArr[(curCol * 3) + 0]; pBuf++;
			*pBuf = palArr[(curCol * 3) + 1]; pBuf++;
			*pBuf = palArr[(curCol * 3) + 2]; pBuf++;
			*pBuf = 0xff; pBuf++;
		}

		tileAddr += 1;
	}
}

void ppu::tileViewerRenderTile8bpp(int px, int py, int tileAddr)
{
	unsigned char* pBuf;
	const int numCols = 256;
	unsigned char palArr[3 * numCols];

	int colidx = (0 * numCols) * 2;

	for (int col = 0;col < numCols;col++)
	{
		unsigned int palcol = (((int)(cgram[colidx + 1] & 0x7f)) << 8) | cgram[colidx];
		int red = palcol & 0x1f; red <<= 3;
		int green = (palcol >> 5) & 0x1f; green <<= 3;
		int blue = (palcol >> 10) & 0x1f; blue <<= 3;

		palArr[(col * 3) + 0] = (unsigned char)red;
		palArr[(col * 3) + 1] = (unsigned char)green;
		palArr[(col * 3) + 2] = (unsigned char)blue;

		colidx += 2;
	}

	//int tileAddr = tileNum * 32;
	//tileAddr += ((bgTileBaseAddress >> (4 * bgnum)) & 0x0f) * 1024 * 4;
	//tileAddr &= 0x7fff;

	int ybase = 0; int yend = 8; int yinc = 1; //int tileAddrInc = 1;

	for (int y = ybase;y != yend;y += yinc)
	{
		pBuf = &vramViewerBitmap[(px * 4) + ((py + y) * ppuResolutionX * 4)];

		const unsigned char b_1 = vram[tileAddr] & 0xff;
		const unsigned char b_2 = vram[tileAddr] >> 8;
		const unsigned char b_3 = vram[tileAddr + 8] & 0xff;
		const unsigned char b_4 = vram[tileAddr + 8] >> 8;
		const unsigned char b_5 = vram[tileAddr + 16] & 0xff;
		const unsigned char b_6 = vram[tileAddr + 16] >> 8;
		const unsigned char b_7 = vram[tileAddr + 24] & 0xff;
		const unsigned char b_8 = vram[tileAddr + 24] >> 8;

		int xbase = 7; int xend = -1; int xinc = -1;

		for (int x = xbase;x != xend;x += xinc)
		{
			const unsigned short int curCol = ((b_1 >> x) & 1) +
				(2 * ((b_2 >> x) & 1)) +
				(4 * ((b_3 >> x) & 1)) +
				(8 * ((b_4 >> x) & 1)) +
				(16 * ((b_5 >> x) & 1)) +
				(32 * ((b_6 >> x) & 1)) +
				(64 * ((b_7 >> x) & 1)) +
				(128 * ((b_8 >> x) & 1));

			*pBuf = palArr[(curCol * 3) + 0]; pBuf++;
			*pBuf = palArr[(curCol * 3) + 1]; pBuf++;
			*pBuf = palArr[(curCol * 3) + 2]; pBuf++;
			*pBuf = 0xff; pBuf++;
		}

		tileAddr += 1;
	}

}

void ppu::tileViewerRenderTiles()
{
	//int tileAddr = 0x0000;
	int tileAddr = 0x2000;
	for (int y = 0;y < 16;y++)
	{
		for (int x = 0;x < 16;x++)
		{
			//tileViewerRenderTile2bpp(x * 8, y * 8, tileAddr);
			//tileViewerRenderTile4bpp(x * 8, y * 8, tileAddr);
			tileViewerRenderTile8bpp(x * 8, y * 8, tileAddr);
			tileAddr += 32;
		}
	}
}

void ppu::renderBackdrop()
{
	unsigned int backdropColor = (((int)(cgram[1] & 0x7f)) << 8) | cgram[0];
	unsigned char red = backdropColor & 0x1f; red <<= 3;
	unsigned char green = (backdropColor >> 5) & 0x1f; green <<= 3;
	unsigned char blue = (backdropColor >> 10) & 0x1f; blue <<= 3;

	for (unsigned int pos = 0;pos < (ppuResolutionX * ppuResolutionY * 4);pos+=4)
	{
		screenFramebuffer[pos] = red;
		screenFramebuffer[pos+1] = green;
		screenFramebuffer[pos+2] = blue;
		screenFramebuffer[pos+3] = 0xff;
	}
}

void ppu::renderBackdropScanline(int scanlinenum)
{
	//if (scanlinenum >= ppuResolutionY) return;

	unsigned int backdropColor = (((int)(cgram[1] & 0x7f)) << 8) | cgram[0];
	unsigned char red = backdropColor & 0x1f; red <<= 3;
	unsigned char green = (backdropColor >> 5) & 0x1f; green <<= 3;
	unsigned char blue = (backdropColor >> 10) & 0x1f; blue <<= 3;

	unsigned int pos = ppuResolutionX * scanlinenum * 4;

	for (unsigned int x=0;x<ppuResolutionX;x++)
	{
		screenFramebuffer[pos] = red;
		screenFramebuffer[pos + 1] = green;
		screenFramebuffer[pos + 2] = blue;
		screenFramebuffer[pos + 3] = 0xff;
		pos += 4;
	}
}

void ppu::renderTileScanline(int bpp, int px, int py, int tileNum, int palId, int bgnum, int xflip, int yflip,int scanlinenum,unsigned char bgpri)
{
	unsigned char* pBuf;
	int maxXvalue = 256;
	unsigned int maxPixel = (ppuResolutionX * ppuResolutionY * 4);
	if ((bgMode&0x07)==0x05)
	{
		maxXvalue = 512;
		maxPixel = (ppuResolutionX*2*ppuResolutionY*2*4);
	}

	// palette setup

	const int numCols = (bpp == 2) ? 4 : (bpp == 4) ? 16 : 256;
	//unsigned char* palArr = new unsigned char[3 * numCols];

	int colidx;
	if (bpp == 2)
	{
		if ((bgMode & 0x07) == 0)
		{
			colidx = ((palId * 4) * 2) + (0x40 * bgnum);
		}
		else
		{
			colidx = ((palId * 4) * 2);
		}
	}
	else if (bpp==4)
	{
		colidx = (palId * numCols) * 2;
	}
	else
	{
		colidx = 0;
	}

	//

	int multiplier = (bpp == 2) ? 8 : (bpp == 4) ? 16 : 32;
	int tileAddr = tileNum * multiplier;
	tileAddr += ((bgTileBaseAddress >> (4 * bgnum)) & 0x0f) * 1024 * 4;
	tileAddr &= 0x7fff;

	int scanlineMod8 = (py+scanlinenum) % 8;

	int ybase = 0; int yend = 8; int yinc = 1; 
	if (yflip)
	{
		ybase = 7; yend = -1; yinc = -1; 
		tileAddr += (7 - scanlineMod8);
	}
	else
	{
		tileAddr += scanlineMod8;
	}

	unsigned int ppos = (px * 4) + (scanlinenum * ppuResolutionX * 4);
	if ((ppos >= 0) && (ppos < maxPixel))
	{
		pBuf = &screenFramebuffer[ppos];

		const unsigned char b_1 = vram[tileAddr] & 0xff;
		const unsigned char b_2 = vram[tileAddr] >> 8;
		const unsigned char b_3 = vram[tileAddr + 8] & 0xff;
		const unsigned char b_4 = vram[tileAddr + 8] >> 8;
		const unsigned char b_5 = vram[tileAddr + 16] & 0xff;
		const unsigned char b_6 = vram[tileAddr + 16] >> 8;
		const unsigned char b_7 = vram[tileAddr + 24] & 0xff;
		const unsigned char b_8 = vram[tileAddr + 24] >> 8;

		int theX = px;
		int xbase = 7; int xend = -1; int xinc = -1;
		if (xflip)
		{
			xbase = 0; xend = 8; xinc = 1;
		}

		for (int x = xbase;x != xend;x += xinc)
		{
			//if ((ppos >= 0) && (ppos < maxPixel))
			{
				unsigned char curCol;

				if (bpp == 2)
				{
					curCol = ((b_1 >> x) & 1) + (2 * ((b_2 >> x) & 1));
				}
				else if (bpp == 4)
				{
					curCol = ((b_1 >> x) & 1) + (2 * ((b_2 >> x) & 1)) + (4 * ((b_3 >> x) & 1)) + (8 * ((b_4 >> x) & 1));
				}
				else
				{
					curCol = ((b_1 >> x) & 1) +
						(2 * ((b_2 >> x) & 1)) +
						(4 * ((b_3 >> x) & 1)) +
						(8 * ((b_4 >> x) & 1)) +
						(16 * ((b_5 >> x) & 1)) +
						(32 * ((b_6 >> x) & 1)) +
						(64 * ((b_7 >> x) & 1)) +
						(128 * ((b_8 >> x) & 1));
				}

				if ((theX >= 0) && (theX < maxXvalue))
				{
					unsigned char* pBgColorAppo;
					unsigned char* pBgPriAppo;
					bool* pBgIsTranspAppo;

					// hi-res for mode 5
					if ((bgMode & 0x07) == 0x05)
					{
						pBgColorAppo = &bgColorAppoHires[bgnum][theX * 4];
						pBgPriAppo = &bgPriorityAppoHires[bgnum][theX];
						pBgIsTranspAppo = &bgIsTransparentAppoHires[bgnum][theX];
					}
					else
					{
						pBgColorAppo = &bgColorAppo[bgnum][theX * 4];
						pBgPriAppo = &bgPriorityAppo[bgnum][theX];
						pBgIsTranspAppo = &bgIsTransparentAppo[bgnum][theX];
					}

					if (bpp == 2)
					{
						if ((curCol % 4) != 0)
						{
							*pBgColorAppo = palarrLookup[(((colidx>>1)+curCol) * 3) + 0]; pBgColorAppo++;
							*pBgColorAppo = palarrLookup[(((colidx >> 1) + curCol) * 3) + 1]; pBgColorAppo++;
							*pBgColorAppo = palarrLookup[(((colidx >> 1) + curCol) * 3) + 2]; pBgColorAppo++;

							*pBgColorAppo = 0xff; 
							*pBgPriAppo = bgpri; 
							*pBgIsTranspAppo = false; 
						}
						else
						{
							//pBuf += 4;
							pBgColorAppo += 4;
							*pBgPriAppo = bgpri; 
							*pBgIsTranspAppo = true; 
						}
					}
					else if (bpp == 4)
					{
						if ((curCol % 16) != 0)
						{
							*pBgColorAppo = palarrLookup[(((palId * numCols)+curCol) * 3) + 0]; pBgColorAppo++;
							*pBgColorAppo = palarrLookup[(((palId * numCols)+ curCol) * 3) + 1]; pBgColorAppo++;
							*pBgColorAppo = palarrLookup[(((palId * numCols)+ curCol) * 3) + 2]; pBgColorAppo++;

							*pBgColorAppo = 0xff; 
							*pBgPriAppo = bgpri; 
							*pBgIsTranspAppo = false; 
						}
						else
						{
							//pBuf += 4;
							pBgColorAppo += 4;
							*pBgPriAppo = bgpri; 
							*pBgIsTranspAppo = true; 
						}
					}
					else
					{
						// direct color TODO

						*pBgColorAppo = palarrLookup[(curCol * 3) + 0]; pBgColorAppo++;
						*pBgColorAppo = palarrLookup[(curCol * 3) + 1]; pBgColorAppo++;
						*pBgColorAppo = palarrLookup[(curCol * 3) + 2]; pBgColorAppo++;
						*pBgColorAppo = 0xff; 
						
						*pBgPriAppo = bgpri; 

						if (curCol==0) *pBgIsTranspAppo = true;
						else *pBgIsTranspAppo = false; 
					}
				}
			}

			ppos += 4;
			theX += 1;
		}

		tileAddr += 1;
	}

	//delete(palArr);
}

void ppu::buildTilemapMap(unsigned short int tilemapMap[][64], int bgSize, int baseTileAddr, unsigned int rowtobuild)
{
	/*
		All tilemaps are 32x32, bits 0-1 simply select the number of 32x32 tilemaps and how they're laid out in memory
		00  32x32   AA
					AA
		01  64x32   AB
					AB
		10  32x64   AA
					BB
		11  64x64   AB
					CD
	*/

	unsigned int tilemapPos = baseTileAddr;

	for (unsigned int y = 0;y < 32;y++)
	{
		if (y == rowtobuild)
		{
			for (int x = 0;x < 32;x++)
			{
				tilemapMap[y][x] = vram[tilemapPos & 0x7fff];
				tilemapPos++;
			}
		}
		else
		{
			tilemapPos += 32;
		}
	}

	if ((bgSize == 0) || (bgSize == 2)) tilemapPos -= 0x400;

	for (unsigned int y = 0;y < 32;y++)
	{
		if (y == rowtobuild)
		{
			for (int x = 32;x < 64;x++)
			{
				tilemapMap[y][x] = vram[tilemapPos & 0x7fff];
				tilemapPos++;
			}
		}
		else
		{
			tilemapPos += 32;
		}
	}

	if (bgSize == 0) tilemapPos -= 0x400;

	for (unsigned int y = 32;y < 64;y++)
	{
		if (y == rowtobuild)
		{
			for (int x = 0;x < 32;x++)
			{
				tilemapMap[y][x] = vram[tilemapPos & 0x7fff];
				tilemapPos++;
			}
		}
		else
		{
			tilemapPos += 32;
		}
	}

	if (bgSize == 0) tilemapPos -= 0x400;
	else if (bgSize == 1) tilemapPos -= 0x800;
	else if (bgSize == 2) tilemapPos -= 0x400;

	for (unsigned int y = 32;y < 64;y++)
	{
		if (y == rowtobuild)
		{
			for (int x = 32;x < 64;x++)
			{
				tilemapMap[y][x] = vram[tilemapPos & 0x7fff];
				tilemapPos++;
			}
		}
		else
		{
			tilemapPos += 32;
		}
	}
}

// VRAM word address of the BG3 tilemap entry at (col, row) in tiles, with the wrapping of its tilemap size
int ppu::bg3TilemapAddress(int col, int row)
{
	const int sc = bgTileMapBaseAddress[2];
	int adr = (((sc >> 2) << 10) & 0x7fff) + ((row & 31) * 32) + (col & 31);
	switch (sc & 3)
	{
		case 1: if (col & 32) adr += 0x400; break;
		case 2: if (row & 32) adr += 0x400; break;
		case 3: if (col & 32) adr += 0x400; if (row & 32) adr += 0x800; break;
	}
	return adr & 0x7fff;
}

void ppu::calcOffsetPerTileScroll(unsigned short int bg3word, unsigned short int bg3word2, int bgnum, int& xscroll, int& yscroll)
{
	/*
	15  bit  8   7  bit  0
		---- ----   ---- ----
		V21. ..SS   SSSS Ssss
		|||    ||   |||| ||||
		|||    ++---++++-++++- New scroll value for this tile. For horizontal values, the bottom three bits are ignored
		||+------------------- Override scroll value for layer 1
		|+-------------------- Override scroll value for layer 2
		+--------------------- Mode 4 only: Scroll direction (0 = horizontal, 1 = vertical)
	*/

	int screenMode = (bgMode & 0x07);

	if (screenMode == 2)
	{
		// the horizontal word (bg3word) and the vertical one (bg3word2) are enabled each by its own bits
		const unsigned short int enableBit = (unsigned short int)(0x2000 << bgnum);
		if (bg3word & enableBit) xscroll = (xscroll & 0x07) | (bg3word & 0x3f8);
		if (bg3word2 & enableBit) yscroll = bg3word2 & 0x3ff;
	}
	else if (screenMode == 4)
	{
		if ((bg3word & 0x4000) && (bgnum == 1))
		{
			int scrollDir = bg3word & 0x8000;
			if (scrollDir == 0)
			{
				// horz
				xscroll = (xscroll & 0x07) | (bg3word & 0x3f8);
			}
			else
			{
				// vert
				yscroll = bg3word & 0x3ff;
			}
		}
		else if ((bg3word & 0x2000) && (bgnum == 0))
		{
			int scrollDir = bg3word & 0x8000;
			if (scrollDir == 0)
			{
				// horz
				xscroll = (xscroll & 0x07) | (bg3word & 0x3f8);
			}
			else
			{
				// vert
				yscroll = bg3word & 0x3ff;
			}
		}
	}
}

// vertical mosaic: the line of the BG to show at line, i.e. the first line of its mosaic block
int ppu::getMosaicLine(int bgnum, int line)
{
	if (!isMosaicActive(bgnum) || (line < mosaicStartLine)) return line;
	const int size = (mosaicReg >> 4) + 1;
	return mosaicStartLine + ((line - mosaicStartLine) / size) * size;
}

// horizontal mosaic: every block of size pixels gets the first pixel of the block (blocks start at x=0)
void ppu::applyHorizontalMosaic(int bgnum)
{
	if (!isMosaicActive(bgnum)) return;
	const int size = (mosaicReg >> 4) + 1;

	for (int x = 0;x < 256;x++)
	{
		const int src = x - (x % size);
		if (src == x) continue;
		memcpy(&bgColorAppo[bgnum][x * 4], &bgColorAppo[bgnum][src * 4], 4);
		bgPriorityAppo[bgnum][x] = bgPriorityAppo[bgnum][src];
		bgIsTransparentAppo[bgnum][x] = bgIsTransparentAppo[bgnum][src];
	}
}

void ppu::renderBGScanline(int bgnum, int bpp, int scanlinenum)
{
	// mosaic is not emulated in the hi-res mode 5
	const bool mosaic = ((bgMode & 0x07) != 0x05) && isMosaicActive(bgnum);
	if (mosaic) scanlinenum = getMosaicLine(bgnum, scanlinenum);

	int baseTileAddr = ((bgTileMapBaseAddress[bgnum] >> 2) << 10) & 0x7fff;

	int bgSize = bgTileMapBaseAddress[bgnum] & 0x3;
	int xscroll = bgScrollX[bgnum] & 0x3ff;
	int yscroll = bgScrollY[bgnum] & 0x3ff;
	// offset-per-tile replaces these for single columns: every column starts again from the registers
	const int registerXscroll = xscroll;
	const int registerYscroll = yscroll;

	/* 8x8 or 16x16 tiles for modes 0-4 */
	int bgTileSize = (bgMode & (0x10 << bgnum));

	int tileDim = 8;
	int tileDimX = 33;
	int tileDimY = 29;

	if (bgTileSize > 0)
	{
		if ((bgMode & 0x07) != 0x05)
		{
			tileDim = 16;
			tileDimX = 17;
			tileDimY = 15;
		}
		else
		{
			tileDim = 16;
		}
	}

	const int y = (scanlinenum - ((scanlinenum) % tileDim)) / tileDim;
	int realy = y + (yscroll / tileDim);
	
	int andery = 0x3f;
	if ((bgSize == 0) || (bgSize == 1)) andery = 0x1f;

	if (((yscroll % tileDim) + (scanlinenum % tileDim)) > (tileDim - 1))
	{
		realy += 1;
	}

	unsigned short int tilemapMap[64][64];
	buildTilemapMap(tilemapMap, bgSize, baseTileAddr, realy & andery);

	for (int x = 0;x < tileDimX;x+= 1)
	{
		if (x != 0)
		{
			// opt
			int screenMode = bgMode & 0x07;

			if ((screenMode == 2) || (screenMode == 4))
			{
				// the offsets come from the BG3 tilemap, at the row and column given by the BG3 scroll registers
				// (mode 2: horizontal offsets on that row, vertical ones on the next)
				const int bg3col = x - 1 + ((bgScrollX[2] & 0x3ff) >> 3);
				const int bg3row = (bgScrollY[2] & 0x3ff) >> 3;

				unsigned short int bg3word = vram[bg3TilemapAddress(bg3col, bg3row)], bg3word2 = 0;
				if ((bgMode & 0x07) == 2) bg3word2 = vram[bg3TilemapAddress(bg3col, bg3row + 1)];

				xscroll = registerXscroll;
				yscroll = registerYscroll;
				calcOffsetPerTileScroll(bg3word, bg3word2, bgnum, xscroll, yscroll);
				realy = y + (yscroll / tileDim);
				if (((yscroll % tileDim) + (scanlinenum % tileDim)) > (tileDim - 1))
				{
					realy += 1;
				}

				buildTilemapMap(tilemapMap, bgSize, baseTileAddr, realy & andery);
			}
		}

		// mode 5 (hi-res): the tiles are always 16 hi-res pixels wide (8 scroll units, 16 tall or not), and the scroll counts
		// in units of 2 hi-res pixels (Rotten Row - Besides: BG2 at 236 was drawn 4 pixels off BG1)
		const bool hires5 = (bgMode & 0x07) == 0x05;
		const int tileW = hires5 ? 8 : tileDim;
		const int fineX = hires5 ? ((xscroll % tileW) * 2) : (xscroll % tileDim);
		int realx = x + (xscroll / tileW);

		int anderx = 0x3f; 
		if ((bgSize == 0) || (bgSize == 2)) anderx = 0x1f;

		unsigned short int vramWord = tilemapMap[realy & andery][realx & anderx];
		const int tileNum = vramWord & 0x3ff;
		const int palId = (vramWord >> 10) & 0x7;
		const unsigned char bgPri = (vramWord >> 13) & 0x01;
		const int xflip = (vramWord >> 14) & 0x01;
		const int yflip = (vramWord >> 15) & 0x01;

		if (hires5)
		{
			// hi-res: a tile is 16 pixels wide, tile N on the left and N+1 on the right (swapped when flipped);
			// 16 tall tiles take N+16/N+17 for the lower half (swapped when V-flipped)
			int halfTile = tileNum;
			if (tileDim == 16)
			{
				bool lowerHalf = ((yscroll + scanlinenum) % tileDim) >= 8;
				if (yflip) lowerHalf = !lowerHalf;
				halfTile = (tileNum + (lowerHalf ? 16 : 0)) & 0x3ff;
			}
			const int leftTile = xflip ? ((halfTile + 1) & 0x3ff) : halfTile;
			const int rightTile = xflip ? halfTile : ((halfTile + 1) & 0x3ff);
			renderTileScanline(bpp, (x * 16) - fineX, yscroll, leftTile, palId, bgnum, xflip, yflip, scanlinenum, bgPri);
			renderTileScanline(bpp, ((x * 16) + 8) - fineX, yscroll, rightTile, palId, bgnum, xflip, yflip, scanlinenum, bgPri);
		}
		else if (tileDim == 8)
		{
			renderTileScanline(bpp, (x * 8) - fineX, yscroll, tileNum, palId, bgnum, xflip, yflip, scanlinenum, bgPri);
		}
		else
		{
			// 16x16: four 8x8 tiles, N and N+1 on top, N+16 and N+17 below. The flips swap the halves too
			// (Yoshi's Island draws the bottom border of its message boxes with the top one, V-flipped)
			bool lowerHalf = ((yscroll + scanlinenum) % tileDim) >= 8;
			if (yflip) lowerHalf = !lowerHalf;
			const int halfTile = (tileNum + (lowerHalf ? 16 : 0)) & 0x3ff;
			const int leftTile = xflip ? ((halfTile + 1) & 0x3ff) : halfTile;
			const int rightTile = xflip ? halfTile : ((halfTile + 1) & 0x3ff);
			renderTileScanline(bpp, (x * 16) - (xscroll % tileDim), yscroll, leftTile, palId, bgnum, xflip, yflip, scanlinenum, bgPri);
			renderTileScanline(bpp, ((x * 16) + 8) - (xscroll % tileDim), yscroll, rightTile, palId, bgnum, xflip, yflip, scanlinenum, bgPri);
		}
	}

	if (mosaic) applyHorizontalMosaic(bgnum);
}



void ppu::renderSpritesScanline(int scanlinenum, bool evalOnly)
{
	spritesEvaluated = true;

	int spriteDimensions[8][2][2] = {
		{{8,8},{16,16}},
		{{8,8},{32,32}},
		{{8,8},{64,64}},
		{{16,16},{32,32}},
		{{16,16},{64,64}},
		{{32,32},{64,64}},
		{{16,32},{32,64}},
		{{16,32},{32,32}},
	};

	const int spriteDim = (obSel >> 5) & 0x7;
	const unsigned int OAMBase = (obSel & 0x07) << 13;

	// 1) range evaluation: the sprites on this line, in OAM order from the first sprite (priority rotation),
	//    at most 32: the next ones are dropped and set "range over"
	struct lineSprite { int x, y, w, h; unsigned char byte3, byte4; };
	lineSprite found[32];
	int numFound = 0;
	const unsigned int firstSprite = oamPriRot ? ((OAMAddr >> 2) & 0x7f) : 0;

	for (unsigned int i = 0;i < 128;i++)
	{
		const unsigned int sprNum = (firstSprite + i) & 0x7f;
		const unsigned char attr = (OAM[512 + (sprNum / 4)] >> ((sprNum % 4) * 2)) & 0b11;
		const int w = spriteDimensions[spriteDim][(attr >> 1) & 1][0];
		const int h = spriteDimensions[spriteDim][(attr >> 1) & 1][1];
		int x = OAM[sprNum * 4];
		if (attr & 0x01) x -= 256;
		const int y = OAM[(sprNum * 4) + 1];

		if (((scanlinenum - y) & 0xff) >= h) continue;
		// off screen horizontally: not counted (X=-256 is, a hardware quirk)
		if ((x <= -w) && (x != -256)) continue;

		if (numFound == 32)
		{
			stat77RangeOver = true;
			spriteRangeOverLines++;
			break;
		}
		found[numFound++] = { x, y, w, h, OAM[(sprNum * 4) + 2], OAM[(sprNum * 4) + 3] };
	}

	// 2) time evaluation and drawing: the 8 pixel slivers of the found sprites are fetched from the last sprite found
	//    back to the first, at most 34 (the next ones are dropped and set "time over"). Drawing in the same order,
	//    the sprites found first (lower OAM index) end up on top
	int slivers = 0;
	for (int s = numFound - 1;s >= 0;s--)
	{
		const lineSprite& spr = found[s];
		const int tileNr = ((spr.byte4 & 1) << 8) | spr.byte3;
		const bool yFlip = (spr.byte4 & 0x80) != 0;
		const bool xFlip = (spr.byte4 & 0x40) != 0;
		const int paletteNum = (spr.byte4 >> 1) & 0b111;
		const unsigned char priority = (spr.byte4 >> 4) & 0b11;

		int row = (scanlinenum - spr.y) & 0xff;
		if (yFlip) row = spr.h - 1 - row;

		for (int col = 0;col < spr.w / 8;col++)
		{
			// sliver of the sprite at screen column col: its data column is mirrored with X flip
			const int screenX = spr.x + col * 8;
			if ((screenX <= -8) || (screenX >= 256)) continue;

			if (slivers == 34)
			{
				stat77TimeOver = true;
				spriteTimeOverLines++;
				return;
			}
			slivers++;
			if (evalOnly) continue;

			const int dataCol = xFlip ? (spr.w / 8 - 1 - col) : col;
			// the column adds to the low 4 bits of the tile number, the row to the high ones, each wrapping on its own
			const int tile = (tileNr & 0x100) | (((tileNr & 0xf0) + (row / 8) * 0x10) & 0xf0) | ((tileNr + dataCol) & 0x0f);
			unsigned int tileAddress = OAMBase + tile * 0x10 + (row % 8);
			if (tile & 0x100) tileAddress += (obSel & 0x18) << 9;

			const unsigned char b_1 = vram[tileAddress & 0x7fff] & 0xff;
			const unsigned char b_2 = vram[tileAddress & 0x7fff] >> 8;
			const unsigned char b_3 = vram[(tileAddress + 8) & 0x7fff] & 0xff;
			const unsigned char b_4 = vram[(tileAddress + 8) & 0x7fff] >> 8;

			for (int px = 0;px < 8;px++)
			{
				const int theEx = screenX + px;
				if ((theEx < 0) || (theEx >= 256)) continue;

				const int shift = xFlip ? px : (7 - px);
				const unsigned short int pixPalIdx = ((b_1 >> shift) & 1) + (2 * ((b_2 >> shift) & 1)) + (4 * ((b_3 >> shift) & 1)) + (8 * ((b_4 >> shift) & 1));

				// transparent pixels leave the pixel (and its priority) of the sprites below untouched
				if (pixPalIdx == 0) continue;

				const unsigned int realColIdx = 128 + (paletteNum * 16) + pixPalIdx;
				unsigned char* pObjColorAppo = &objColorAppo[theEx * 4];
				pObjColorAppo[0] = palarrLookup[(realColIdx * 3) + 0];
				pObjColorAppo[1] = palarrLookup[(realColIdx * 3) + 1];
				pObjColorAppo[2] = palarrLookup[(realColIdx * 3) + 2];
				pObjColorAppo[3] = 0xff;
				objPriorityAppo[theEx] = priority;
				objIsTransparentAppo[theEx] = false;
				objPaletteAppo[theEx] = (unsigned char)paletteNum;
			}
		}
	}
}

void ppu::resetAppoBuffers()
{
	for (unsigned int x = 0;x < 256;x++)
	{
		bgPriorityAppo[0][x] = 2; 
		bgPriorityAppo[1][x] = 2; 
		bgPriorityAppo[2][x] = 2; 
		bgPriorityAppo[3][x] = 2;

		bgIsTransparentAppo[0][x] = true; bgIsTransparentAppo[1][x] = true; bgIsTransparentAppo[2][x] = true; bgIsTransparentAppo[3][x] = true;

		bgColorAppo[0][(x * 4) + 0] = 0; bgColorAppo[0][(x * 4) + 1] = 0; bgColorAppo[0][(x * 4) + 2] = 0; bgColorAppo[0][(x * 4) + 3] = 0;
		bgColorAppo[1][(x * 4) + 0] = 0; bgColorAppo[1][(x * 4) + 1] = 0; bgColorAppo[1][(x * 4) + 2] = 0; bgColorAppo[1][(x * 4) + 3] = 0;
		bgColorAppo[2][(x * 4) + 0] = 0; bgColorAppo[2][(x * 4) + 1] = 0; bgColorAppo[2][(x * 4) + 2] = 0; bgColorAppo[2][(x * 4) + 3] = 0;
		bgColorAppo[3][(x * 4) + 0] = 0; bgColorAppo[3][(x * 4) + 1] = 0; bgColorAppo[3][(x * 4) + 2] = 0; bgColorAppo[3][(x * 4) + 3] = 0;

		objColorAppo[(x * 4) + 0] = 0; objColorAppo[(x * 4) + 1] = 0; objColorAppo[(x * 4) + 2] = 0; objColorAppo[(x * 4) + 3] = 0;
		objPriorityAppo[x] = 0; 
		objIsTransparentAppo[x] = true; 
		objPaletteAppo[x] = 0;
	}
}

void ppu::resetAppoBuffersHires()
{
	for (unsigned int x = 0;x < 512;x++)
	{
		bgPriorityAppoHires[0][x] = 2;
		bgPriorityAppoHires[1][x] = 2;
		bgPriorityAppoHires[2][x] = 2;
		bgPriorityAppoHires[3][x] = 2;

		bgIsTransparentAppoHires[0][x] = true; bgIsTransparentAppoHires[1][x] = true; bgIsTransparentAppoHires[2][x] = true; bgIsTransparentAppoHires[3][x] = true;

		bgColorAppoHires[0][(x * 4) + 0] = 0; bgColorAppoHires[0][(x * 4) + 1] = 0; bgColorAppoHires[0][(x * 4) + 2] = 0; bgColorAppoHires[0][(x * 4) + 3] = 0;
		bgColorAppoHires[1][(x * 4) + 0] = 0; bgColorAppoHires[1][(x * 4) + 1] = 0; bgColorAppoHires[1][(x * 4) + 2] = 0; bgColorAppoHires[1][(x * 4) + 3] = 0;
		bgColorAppoHires[2][(x * 4) + 0] = 0; bgColorAppoHires[2][(x * 4) + 1] = 0; bgColorAppoHires[2][(x * 4) + 2] = 0; bgColorAppoHires[2][(x * 4) + 3] = 0;
		bgColorAppoHires[3][(x * 4) + 0] = 0; bgColorAppoHires[3][(x * 4) + 1] = 0; bgColorAppoHires[3][(x * 4) + 2] = 0; bgColorAppoHires[3][(x * 4) + 3] = 0;

		objColorAppo[((x>>1) * 4) + 0] = 0; objColorAppo[((x >> 1) * 4) + 1] = 0; objColorAppo[((x >> 1) * 4) + 2] = 0; objColorAppo[((x >> 1) * 4) + 3] = 0;
		objPriorityAppo[x>>1] = 0;
		objIsTransparentAppo[x>>1] = true;
	}
}

/* this fantastic code comes from https://github.com/angelo-wf/LakeSnes */

void ppu::calculateMode7Starts(int y)
{
	// expand 13-bit values to signed values
	int hScroll = ((signed short int)(m7matrix[6] << 3)) >> 3;
	int vScroll = ((signed short int)(m7matrix[7] << 3)) >> 3;
	int xCenter = ((signed short int)(m7matrix[4] << 3)) >> 3;
	int yCenter = ((signed short int)(m7matrix[5] << 3)) >> 3;

	int clippedH = hScroll - xCenter;
	int clippedV = vScroll - yCenter;
	clippedH = (clippedH & 0x2000) ? (clippedH | ~1023) : (clippedH & 1023);
	clippedV = (clippedV & 0x2000) ? (clippedV | ~1023) : (clippedV & 1023);

	unsigned char ry = (unsigned char)(m7yFlip ? 255 - y : y);
	m7startX = (
		((m7matrix[0] * clippedH) & ~63) +
		((m7matrix[1] * ry) & ~63) +
		((m7matrix[1] * clippedV) & ~63) +
		(xCenter << 8)
		);
	m7startY = (
		((m7matrix[2] * clippedH) & ~63) +
		((m7matrix[3] * ry) & ~63) +
		((m7matrix[3] * clippedV) & ~63) +
		(yCenter << 8)
		);
}

unsigned char ppu::getPixelForMode7(int x, int layer, bool priority) 
{
	priority = priority; layer = layer;
	//priority++;
	//layer++;

	unsigned char rx = (unsigned char)(m7xFlip ? 255 - x : x);
	int xPos = (m7startX + m7matrix[0] * rx) >> 8;
	int yPos = (m7startY + m7matrix[2] * rx) >> 8;
	bool outsideMap = xPos < 0 || xPos >= 1024 || yPos < 0 || yPos >= 1024;
	xPos &= 0x3ff;
	yPos &= 0x3ff;
	if (!m7largeField) outsideMap = false;
	unsigned char tile = outsideMap ? 0 : vram[(yPos >> 3) * 128 + (xPos >> 3)] & 0xff;
	unsigned char pixel = outsideMap && !m7charFill ? 0 : vram[tile * 64 + (yPos & 7) * 8 + (xPos & 7)] >> 8;
	/*if (layer == 1) {
		if (((bool)(pixel & 0x80)) != priority) return 0;
		return pixel & 0x7f;
	}*/
	return pixel;
}

// fills the BG1 layer buffers (and BG2 when EXTBG is enabled) with the mode 7 scanline; mixLayers composes them with sprites,
// windows and color math like for the other modes. Color 0 is transparent.
void ppu::renderMode7Scanline(int scanlinenum)
{
	// vertical mosaic with the BG1 bit (scanline N renders the line N+1)
	calculateMode7Starts(getMosaicLine(0, scanlinenum + 1) - 1);

	const bool extBg = (setini & 0x40) != 0;

	for (int x = 0;x < 256;x++)
	{
		const int colNum = getPixelForMode7(x, 0, false);

		// BG1: 8-bit color, no priority
		if (colNum != 0)
		{
			unsigned char* pCol = &bgColorAppo[0][x * 4];
			if ((cgwSel & 0x01) == 0)
			{
				pCol[0] = palarrLookup[(colNum * 3) + 0];
				pCol[1] = palarrLookup[(colNum * 3) + 1];
				pCol[2] = palarrLookup[(colNum * 3) + 2];
			}
			else
			{
				// direct color
				pCol[0] = (unsigned char)((((colNum & 0x7) << 2) | ((colNum & 0x100) >> 7)) << 3);
				pCol[1] = (unsigned char)((((colNum & 0x38) >> 1) | ((colNum & 0x200) >> 8)) << 3);
				pCol[2] = (unsigned char)((((colNum & 0xc0) >> 3) | ((colNum & 0x400) >> 8)) << 3);
			}
			pCol[3] = 0xff;
			bgIsTransparentAppo[0][x] = false;
			bgPriorityAppo[0][x] = 0;
		}

		// EXTBG BG2: 7-bit color, bit 7 is the priority
		if (extBg && ((colNum & 0x7f) != 0))
		{
			unsigned char* pCol = &bgColorAppo[1][x * 4];
			pCol[0] = palarrLookup[((colNum & 0x7f) * 3) + 0];
			pCol[1] = palarrLookup[((colNum & 0x7f) * 3) + 1];
			pCol[2] = palarrLookup[((colNum & 0x7f) * 3) + 2];
			pCol[3] = 0xff;
			bgIsTransparentAppo[1][x] = false;
			bgPriorityAppo[1][x] = (unsigned char)(colNum >> 7);
		}
	}

	applyHorizontalMosaic(0);
	if (extBg) applyHorizontalMosaic(1);
}

// returns true if x is inside the combined window area described by sel (4 bits: W1 invert, W1 enable, W2 invert, W2 enable)
// and logic (2 bits: 0=OR, 1=AND, 2=XOR, 3=XNOR); false if no window is enabled for the layer
bool ppu::isInsideWindow(int x, unsigned char sel, unsigned char logic)
{
	const bool w1Enabled = (sel & 0x02) != 0;
	const bool w2Enabled = (sel & 0x08) != 0;
	if (!w1Enabled && !w2Enabled) return false;

	// a window with left > right is empty
	bool w1 = (x >= windowxpos[0][0]) && (x <= windowxpos[0][1]);
	bool w2 = (x >= windowxpos[1][0]) && (x <= windowxpos[1][1]);
	if (sel & 0x01) w1 = !w1;
	if (sel & 0x04) w2 = !w2;

	if (!w2Enabled) return w1;
	if (!w1Enabled) return w2;

	switch (logic & 0x03)
	{
		case 0: return w1 || w2;
		case 1: return w1 && w2;
		case 2: return w1 != w2;
		default: return w1 == w2;
	}
}

// computes, for pixel x, which layers (bits 0-3 BG1-BG4, bit 4 OBJ) are masked by windows on the main and sub screen,
// and whether x is inside the color window (used by CGWSEL)
void ppu::applyWindows(int x, unsigned char& mainHidden, unsigned char& subHidden, bool& insideColorWindow)
{
	unsigned char inWindow = 0;
	if (isInsideWindow(x, w12sel & 0x0f, wbglog & 0x03)) inWindow |= 0x01;
	if (isInsideWindow(x, w12sel >> 4, (wbglog >> 2) & 0x03)) inWindow |= 0x02;
	if (isInsideWindow(x, w34sel & 0x0f, (wbglog >> 4) & 0x03)) inWindow |= 0x04;
	if (isInsideWindow(x, w34sel >> 4, (wbglog >> 6) & 0x03)) inWindow |= 0x08;
	if (isInsideWindow(x, wobjsel & 0x0f, wobjlog & 0x03)) inWindow |= 0x10;

	// a layer is masked only on the screens (TMW/TSW) where its window is enabled
	mainHidden = inWindow & windowTMW & 0x1f;
	subHidden = inWindow & windowTSW & 0x1f;

	insideColorWindow = isInsideWindow(x, wobjsel >> 4, (wobjlog >> 2) & 0x03);
}

void ppu::upskaleToHires(unsigned int scanlinenn)
{
	unsigned char* pfbuf = &screenFramebuffer[scanlinenn * ppuResolutionX * 4];
	unsigned char* pfbufhi = &screenFramebufferHires[(scanlinenn *2) * ppuResolutionX*2 * 4];
	for (unsigned int x = 0;x < 256;x++)
	{
		*pfbufhi = pfbuf[0]; *(pfbufhi+ (ppuResolutionX * 2 * 4)) = pfbuf[0]; pfbufhi++;
		*pfbufhi = pfbuf[1]; *(pfbufhi + (ppuResolutionX * 2 * 4)) = pfbuf[1]; pfbufhi++;
		*pfbufhi = pfbuf[2]; *(pfbufhi + (ppuResolutionX * 2 * 4)) = pfbuf[2]; pfbufhi++;
		*pfbufhi = pfbuf[3]; *(pfbufhi + (ppuResolutionX * 2 * 4)) = pfbuf[3]; pfbufhi++;
		*pfbufhi = pfbuf[0]; *(pfbufhi + (ppuResolutionX * 2 * 4)) = pfbuf[0]; pfbufhi++;
		*pfbufhi = pfbuf[1]; *(pfbufhi + (ppuResolutionX * 2 * 4)) = pfbuf[1]; pfbufhi++;
		*pfbufhi = pfbuf[2]; *(pfbufhi + (ppuResolutionX * 2 * 4)) = pfbuf[2]; pfbufhi++;
		*pfbufhi = pfbuf[3]; *(pfbufhi + (ppuResolutionX * 2 * 4)) = pfbuf[3]; pfbufhi++;
		pfbuf += 4;
	}
}

unsigned char ppu::clampAdd(unsigned char a, unsigned char b,bool div2)
{
	int ai = a; int bi = b;
	int sum = ai + bi;
	if (div2) sum /= 2;
	if (sum > 255) return 255;
	return (unsigned char)sum;
}

unsigned char ppu::clampSub(unsigned char a, unsigned char b,bool div2)
{
	int ai = a; int bi = b;
	int diff = ai - bi;
	if (div2) diff /= 2;
	if (diff<0) return 0;
	return (unsigned char)diff;
}

void ppu::doColorMath(int maincol, bool canHalve, unsigned char redm, unsigned char greenm, unsigned char bluem,
	unsigned char reds, unsigned char greens, unsigned char blues,
	unsigned char& red, unsigned char& green, unsigned char& blue,
	unsigned char objPalette)
{
	/*
	  2131h - CGADSUB - Color Math Control Register B (W)
	  7    Color Math Add/Subtract        (0=Add; Main+Sub, 1=Subtract; Main-Sub)
	  6    Color Math "Div2" Half Result  (0=No divide, 1=Divide result by 2)
	  5    Color Math when Main Screen = Backdrop        (0=Off, 1=On) ;\
	  4    Color Math when Main Screen = OBJ/Palette4..7 (0=Off, 1=On) ; OFF: Show Raw Main,
	  3    Color Math when Main Screen = BG4             (0=Off, 1=On) ;   or
	  2    Color Math when Main Screen = BG3             (0=Off, 1=On) ; ON: Show
	  1    Color Math when Main Screen = BG2             (0=Off, 1=On) ; Main+/-Sub
	  0    Color Math when Main Screen = BG1             (0=Off, 1=On) ;/
	*/

	bool colorMathAdd = ((cgaddsub & 0x80) == 0);
	bool colorMathDiv2= ((cgaddsub & 0x40) == 0x40) && canHalve;

	if (
				(((cgaddsub & 0x20) == 0x20) && (maincol == -1)) ||
				(((cgaddsub & 0x10) == 0x10) && (maincol == 4) && ((objPalette >= 4) && (objPalette <= 7))) ||
				(((cgaddsub & 0x01) == 0x01) && (maincol == 0)) ||
				(((cgaddsub & 0x02) == 0x02) && (maincol == 1)) ||
				(((cgaddsub & 0x04) == 0x04) && (maincol == 2)) ||
				(((cgaddsub & 0x08) == 0x08) && (maincol == 3))
		)
	{
		if (colorMathAdd)
		{
			red = clampAdd(redm, reds, colorMathDiv2);
			green = clampAdd(greenm, greens, colorMathDiv2);
			blue = clampAdd(bluem, blues, colorMathDiv2);
		}
		else
		{
			red = clampSub(redm, reds, colorMathDiv2);
			green = clampSub(greenm, greens, colorMathDiv2);
			blue = clampSub(bluem, blues, colorMathDiv2);
		}
	}
	else
	{
		red = redm; green = greenm; blue = bluem;
	}
}

// layer priority order, front to back, for each BG mode (layer: 0-3 BG1-BG4, 4 OBJ; prio: tile priority bit or OBJ priority 0-3)
static const ppuLayerPriority layerOrderMode0[] = {
	{4,3}, {0,1}, {1,1}, {4,2}, {0,0}, {1,0}, {4,1}, {2,1}, {3,1}, {4,0}, {2,0}, {3,0}
};
static const ppuLayerPriority layerOrderMode1[] = {
	{4,3}, {0,1}, {1,1}, {4,2}, {0,0}, {1,0}, {4,1}, {2,1}, {4,0}, {2,0}
};
static const ppuLayerPriority layerOrderMode1Bg3Priority[] = {
	{2,1}, {4,3}, {0,1}, {1,1}, {4,2}, {0,0}, {1,0}, {4,1}, {4,0}, {2,0}
};
static const ppuLayerPriority layerOrderMode2to5[] = {
	{4,3}, {0,1}, {4,2}, {1,1}, {4,1}, {0,0}, {4,0}, {1,0}
};
// mode 7: BG1 has no priority bit; BG2 exists only with EXTBG and uses pixel bit 7 as priority
static const ppuLayerPriority layerOrderMode7[] = {
	{4,3}, {4,2}, {1,1}, {4,1}, {0,0}, {4,0}, {1,0}
};

void ppu::getLayerOrder(int screenMode, bool bg3Priority, const ppuLayerPriority*& order, int& len)
{
	if (screenMode == 0)
	{
		order = layerOrderMode0; len = (int)(sizeof(layerOrderMode0) / sizeof(layerOrderMode0[0]));
	}
	else if (screenMode == 1)
	{
		if (bg3Priority) { order = layerOrderMode1Bg3Priority; len = (int)(sizeof(layerOrderMode1Bg3Priority) / sizeof(layerOrderMode1Bg3Priority[0])); }
		else { order = layerOrderMode1; len = (int)(sizeof(layerOrderMode1) / sizeof(layerOrderMode1[0])); }
	}
	else if (screenMode == 7)
	{
		order = layerOrderMode7; len = (int)(sizeof(layerOrderMode7) / sizeof(layerOrderMode7[0]));
	}
	else
	{
		order = layerOrderMode2to5; len = (int)(sizeof(layerOrderMode2to5) / sizeof(layerOrderMode2to5[0]));
	}
}

// returns the topmost non transparent layer at x among the ones enabled in designation (TM/TS) and not masked by windows, -1 for backdrop
int ppu::selectTopLayer(int x, const ppuLayerPriority* order, int len, int designation, unsigned char hidden)
{
	const unsigned char visible = (unsigned char)(designation & 0x1f) & ~hidden;
	if (visible == 0) return -1;

	for (int i = 0;i < len;i++)
	{
		const int layer = order[i].layer;
		if (!(visible & (1 << layer))) continue;

		if (layer == 4)
		{
			if ((!objIsTransparentAppo[x]) && (objPriorityAppo[x] == order[i].prio)) return 4;
		}
		else
		{
			if ((!bgIsTransparentAppo[layer][x]) && (bgPriorityAppo[layer][x] == order[i].prio)) return layer;
		}
	}
	return -1;
}

void ppu::mixLayers(int scanlinenum, int screenMode)
{
	bool bg3_priority = (bgMode & 0x08) != 0;
	unsigned char* pfbuf = &screenFramebuffer[scanlinenum * ppuResolutionX * 4];

	const ppuLayerPriority* layerOrder = nullptr;
	int layerOrderLen = 0;
	getLayerOrder(screenMode, bg3_priority, layerOrder, layerOrderLen);

	for (int x = 0;x < 256;x++)
	{
		unsigned char mainHidden = 0, subHidden = 0;
		bool insideColorWindow = false;
		applyWindows(x, mainHidden, subHidden, insideColorWindow);

		// topmost visible layer on main and sub screen: 0-3 BG1-BG4, 4 OBJ, -1 backdrop
		const int finalColMain = selectTopLayer(x, layerOrder, layerOrderLen, mainScreenDesignation, mainHidden);
		const int finalColSub = selectTopLayer(x, layerOrder, layerOrderLen, subScreenDesignation, subHidden);

		unsigned char redm=0, greenm=0, bluem=0;
		unsigned char reds=0, greens=0, blues=0;

		//2130h - CGWSEL - Color Math Control Register A(W)
		//	7 - 6  Force Main Screen Black(3 = Always, 2 = MathWindow, 1 = NotMathWin, 0 = Never)

		bool mainForcedBlack = false;
		if (
			(((cgwSel & 0xc0) != 0x0)) &&
			(
				(((cgwSel & 0xc0) == 0xc0)) ||
				((!insideColorWindow) && ((cgwSel & 0xc0) == 0x40)) ||
				((insideColorWindow) && ((cgwSel & 0xc0) == 0x80))
				)
			)
		{
			mainForcedBlack = true;
		}
		else if (finalColMain == -1)
		{
			redm = palarrLookup[0];
			greenm = palarrLookup[1];
			bluem = palarrLookup[2];
		}
		else if (finalColMain < 4)
		{
			redm = bgColorAppo[finalColMain][(x * 4) + 0];
			greenm = bgColorAppo[finalColMain][(x * 4) + 1];
			bluem = bgColorAppo[finalColMain][(x * 4) + 2];
		}
		else if (finalColMain == 4)
		{
			redm = objColorAppo[(x * 4) + 0];
			greenm = objColorAppo[(x * 4) + 1];
			bluem = objColorAppo[(x * 4) + 2];
		}

		bool subScreenEnabled = (cgwSel & 0x02) == 0x02;

		//	5 - 4  Color Math Enable (0 = Always, 1 = MathWindow, 2 = NotMathWin, 3 = Never)
		if (
			((cgwSel & 0x30) == 0x00) ||
			(((cgwSel & 0x30) == 0x10) && insideColorWindow) ||
			(((cgwSel & 0x30) == 0x20) && !insideColorWindow)
			)
		{
			// we have color math enabled, let's mix the colors
			if ((finalColSub == -1)||(!subScreenEnabled))
			{
				reds = coldataColor[0];
				greens = coldataColor[1];
				blues = coldataColor[2];
			}
			else if (finalColSub < 4)
			{
				reds = bgColorAppo[finalColSub][(x * 4) + 0];
				greens = bgColorAppo[finalColSub][(x * 4) + 1];
				blues = bgColorAppo[finalColSub][(x * 4) + 2];
			}
			else if (finalColSub == 4)
			{
				reds = objColorAppo[(x * 4) + 0];
				greens = objColorAppo[(x * 4) + 1];
				blues = objColorAppo[(x * 4) + 2];
			}

			// the result is not halved where the subscreen is selected but transparent (the fixed color is used instead: Puzzle
			// Bobble's title has an empty subscreen), nor where the main screen is forced to black
			const bool canHalve = !(subScreenEnabled && (finalColSub == -1)) && !mainForcedBlack;

			unsigned char red, green, blue;
			doColorMath(finalColMain, canHalve, redm, greenm, bluem, reds, greens, blues, red, green, blue, objPaletteAppo[x]);

			*pfbuf = red; pfbuf++;
			*pfbuf = green; pfbuf++;
			*pfbuf = blue; pfbuf++;
			*pfbuf = 0xff; pfbuf++;
		}
		else
		{
			// no color math
			*pfbuf = redm; pfbuf++;
			*pfbuf = greenm; pfbuf++;
			*pfbuf = bluem; pfbuf++;
			*pfbuf = 0xff; pfbuf++;
		}

	}
}

// mode 5: composes a 512 pixel line from the hi-res BG buffers and the sprites (256 wide, each pixel twice) with the
// mode 5 priorities, into row (and also into row2 if given: non interlaced lines fill two framebuffer rows)
void ppu::composeHiresLine(unsigned char* row, unsigned char* row2)
{
	unsigned int backdropColor = (((int)(cgram[1] & 0x7f)) << 8) | cgram[0];
	const unsigned char backdrop[3] = { (unsigned char)((backdropColor & 0x1f) << 3), (unsigned char)(((backdropColor >> 5) & 0x1f) << 3), (unsigned char)(((backdropColor >> 10) & 0x1f) << 3) };

	for (int x = 0;x < 512;x++)
	{
		const int ox = x >> 1;
		int finalCol = -1;

		if (objPriorityAppo[ox] == 3 && (!objIsTransparentAppo[ox])) finalCol = 4;
		else if ((bgPriorityAppoHires[0][x] == 1) && (!bgIsTransparentAppoHires[0][x])) finalCol = 0;
		else if (objPriorityAppo[ox] == 2 && (!objIsTransparentAppo[ox])) finalCol = 4;
		else if ((bgPriorityAppoHires[1][x] == 1) && (!bgIsTransparentAppoHires[1][x])) finalCol = 1;
		else if (objPriorityAppo[ox] == 1 && (!objIsTransparentAppo[ox])) finalCol = 4;
		else if ((bgPriorityAppoHires[0][x] == 0) && (!bgIsTransparentAppoHires[0][x])) finalCol = 0;
		else if (objPriorityAppo[ox] == 0 && (!objIsTransparentAppo[ox])) finalCol = 4;
		else if ((bgPriorityAppoHires[1][x] == 0) && (!bgIsTransparentAppoHires[1][x])) finalCol = 1;

		const unsigned char* src = backdrop;
		if (finalCol == 4) src = &objColorAppo[ox * 4];
		else if (finalCol >= 0) src = &bgColorAppoHires[finalCol][x * 4];

		unsigned char* p = &row[x * 4];
		p[0] = src[0]; p[1] = src[1]; p[2] = src[2]; p[3] = 0xff;
		if (row2)
		{
			unsigned char* p2 = &row2[x * 4];
			p2[0] = src[0]; p2[1] = src[1]; p2[2] = src[2]; p2[3] = 0xff;
		}
	}
}

void ppu::renderScanline(int scanlinenum)
{
	if ((scanlinenum < 0) || (scanlinenum >= (int)ppuResolutionY)) return;

	/*
		7-2  SC Base Address in VRAM (in 1K-word steps, aka 2K-byte steps)
		1-0  SC Size (0=One-Screen, 1=V-Mirror, 2=H-Mirror, 3=Four-Screen)
						(0=32x32, 1=64x32, 2=32x64, 3=64x64 tiles)
					(0: SC0 SC0    1: SC0 SC1  2: SC0 SC0  3: SC0 SC1   )
					(   SC0 SC0       SC0 SC1     SC1 SC1     SC2 SC3   )
		Specifies the BG Map addresses in VRAM. The "SCn" screens consists of 32x32 tiles each.
	*/

	if (screenDisabled)
	{
		// TODO
	}

	spritesEvaluated = false;
	resetAppoBuffers();


	// rendering depends on screen mode
	int screenMode = (bgMode & 0x07);

	if (screenMode == 0)
	{
		// 0      4-color     4-color     4-color     4-color   ;Normal   
		for (int bg = 0;bg < 4;bg++)
		{
			if ( (((mainScreenDesignation & 0x1f) & (1 << bg)) > 0) || (((subScreenDesignation & 0x1f) & (1 << bg)) > 0) )
			{
				renderBGScanline(bg, 2, scanlinenum+1);
			}
		}

		if ((mainScreenDesignation & 0x10) || (subScreenDesignation & 0x10))
		{
			renderSpritesScanline(scanlinenum);
		}

		mixLayers(scanlinenum, screenMode);
		upskaleToHires(scanlinenum);
	}
	else if (screenMode == 0x01)
	{
		// 1      16-color    16-color    4-color     -         ;Normal

		if (((((mainScreenDesignation & 0x1f) & (1 << 2)) > 0) || (((subScreenDesignation & 0x1f) & (1 << 2)))) && isBgActive[2] ) renderBGScanline(2, 2, scanlinenum + 1);
		if (((((mainScreenDesignation & 0x1f) & (1 << 1)) > 0) || (((subScreenDesignation & 0x1f) & (1 << 1)))) && isBgActive[1] ) renderBGScanline(1, 4, scanlinenum+1);
		if (((((mainScreenDesignation & 0x1f) & (1 << 0)) > 0) || (((subScreenDesignation & 0x1f) & (1 << 0)))) && isBgActive[0]) renderBGScanline(0, 4, scanlinenum + 1);
		
		if ((mainScreenDesignation & 0x10)|| (subScreenDesignation & 0x10))
		{
			renderSpritesScanline(scanlinenum);
		}

		mixLayers(scanlinenum, screenMode);
		upskaleToHires(scanlinenum);
	}
	else if (screenMode == 0x02)
	{
		// 1      16-color    16-color    opt     -         ;Normal
		if ((((mainScreenDesignation & 0x1f) & (1 << 1)) > 0) || (((subScreenDesignation & 0x1f) & (1 << 1)) > 0)) renderBGScanline(1, 4, scanlinenum+1);
		if ((((mainScreenDesignation & 0x1f) & (1 << 0)) > 0) || (((subScreenDesignation & 0x1f) & (1 << 0)) > 0)) renderBGScanline(0, 4, scanlinenum+1);

		if ((mainScreenDesignation & 0x10) || (subScreenDesignation & 0x10))
		{
			renderSpritesScanline(scanlinenum);
		}

		mixLayers(scanlinenum, screenMode);
		upskaleToHires(scanlinenum);
	}
	else if (screenMode == 0x03)
	{
		// 3      256-color   16-color    -           -         ;Normal   
		if ( ( (((mainScreenDesignation & 0x1f) & (1 << 1)) > 0) || (((subScreenDesignation & 0x1f) & (1 << 1))) ) && isBgActive[1]) renderBGScanline(1, 4, scanlinenum+1);
		if ( ((((mainScreenDesignation & 0x1f) & (1 << 0)) > 0) || (((subScreenDesignation & 0x1f) & (1 << 0)))) && isBgActive[0]) renderBGScanline(0, 8, scanlinenum+1);

		if ((mainScreenDesignation & 0x10) || (subScreenDesignation & 0x10))
		{
			renderSpritesScanline(scanlinenum);
		}

		mixLayers(scanlinenum, screenMode);
		upskaleToHires(scanlinenum);
	}
	else if (screenMode == 0x04)
	{
		if ( (((mainScreenDesignation & 0x1f) & (1 << 1)) > 0) || (((subScreenDesignation & 0x1f) & (1 << 1)) > 0) ) renderBGScanline(1, 2, scanlinenum+1);
		if ( (((mainScreenDesignation & 0x1f) & (1 << 0)) > 0) || (((subScreenDesignation & 0x1f) & (1 << 0)) > 0) ) renderBGScanline(0, 8, scanlinenum+1);

		if ((mainScreenDesignation & 0x10) || (subScreenDesignation & 0x10))
		{
			renderSpritesScanline(scanlinenum);
		}

		mixLayers(scanlinenum, screenMode);
		upskaleToHires(scanlinenum);
	}
	else if (screenMode == 0x05)
	{
		// hi-res: 512 pixels per line, BG1 4bpp and BG2 2bpp. With interlace (SETINI bit 0) the two framebuffer rows of
		// the line show two different BG lines, otherwise the same line on both
		resetAppoBuffersHires();

		if (mainScreenDesignation & 0x10) renderSpritesScanline(scanlinenum);

		const bool bg1 = (mainScreenDesignation & 0x01) && isBgActive[0];
		const bool bg2 = (mainScreenDesignation & 0x02) && isBgActive[1];
		unsigned char* row0 = &screenFramebufferHires[(scanlinenum * 2) * ppuResolutionX * 2 * 4];
		unsigned char* row1 = row0 + (ppuResolutionX * 2 * 4);

		if (setini & 0x01)
		{
			for (int field = 0;field < 2;field++)
			{
				if (bg1) renderBGScanline(0, 4, ((scanlinenum + 1) * 2) + field);
				if (bg2) renderBGScanline(1, 2, ((scanlinenum + 1) * 2) + field);
				composeHiresLine(field ? row1 : row0, nullptr);
			}
		}
		else
		{
			if (bg1) renderBGScanline(0, 4, scanlinenum + 1);
			if (bg2) renderBGScanline(1, 2, scanlinenum + 1);
			composeHiresLine(row0, row1);
		}
	}
	else if (screenMode == 0x07)
	{
		renderMode7Scanline(scanlinenum);

		if ((mainScreenDesignation & 0x10) || (subScreenDesignation & 0x10))
		{
			renderSpritesScanline(scanlinenum);
		}

		mixLayers(scanlinenum, screenMode);
		upskaleToHires(scanlinenum);
	}

	// the PPU evaluates the sprites of every line out of forced blank, also when OBJ is on neither screen:
	// range/time over (STAT77) is set anyway
	if ((!spritesEvaluated) && ((iniDisp & 0x80) == 0)) renderSpritesScanline(scanlinenum, true);

	// final pass, master brightness!
	int brightness = iniDisp & 0x0f;
	if ((iniDisp & 0x80) == 0x80) brightness = 0;

	if (brightness != 15)
	{
		const unsigned int pos = (scanlinenum*2) * ppuResolutionX*2 * 4;
		unsigned char* pFrameBuf = &screenFramebufferHires[pos];
		for (unsigned int x = 0;x < ppuResolutionX*2*2;x++)
		{
			*pFrameBuf = brightnessLookup[((*pFrameBuf) * 16) + brightness];
			pFrameBuf++;
			*pFrameBuf = brightnessLookup[((*pFrameBuf) * 16) + brightness];
			pFrameBuf++;
			*pFrameBuf = brightnessLookup[((*pFrameBuf) * 16) + brightness];
			pFrameBuf += 2;
		}
	}
}

void ppu::checkTimerIRQ(unsigned int clockFrom, unsigned int clockTo, mmu& theMMU, cpu5a22& theCPU)
{
	/*
		4200h bits 5-4 - H/V IRQ
		0 = Disable, 1 = H only (every scanline at H=HTIME), 2 = V only (at V=VTIME, H=0), 3 = both (at V=VTIME, H=HTIME)
		The IRQ unit sees the counters late: the flag ($4211) is set at master clock HTIME*4+14 of the line, or 10 if HTIME is 0
		or V only, and the CPU takes the interrupt timerIRQToCPU clocks later (see also bsnes and Mesen).
		Mortal Kombat II waits (WAI) for H=280 of line 215 and then sets a V IRQ on the same line 215, counting on being already
		on line 216: if the first IRQ comes early, the second one fires at once, the game's frame routine runs twice and its
		VRAM transfers end after the vblank, where they are lost
	*/
	const bool hEnabled = theMMU.isHIRQEnabled();
	const bool vEnabled = theMMU.isVIRQEnabled();
	if (!hEnabled && !vEnabled) return;
	if (vEnabled && (scanline != theMMU.getVIRQScanline())) return;

	const unsigned int hTime = hEnabled ? theMMU.getHIRQPos() : 0;
	if (hTime > 339) return; // past the end of the line: never
	const unsigned int target = (std::min)((hTime == 0) ? 10u : ((hTime * 4) + 14), lineMasterClocks() - 1);
	if ((target >= clockFrom) && (target < clockTo))
	{
		theMMU.setIrqTriggered();
		timerIRQCountdown = timerIRQToCPU;
		advanceTimerIRQ((int)(clockTo - target), theMMU, theCPU);
	}
}

// the timer IRQ reaches the CPU timerIRQToCPU clocks after its flag, if it has not been acknowledged in the meantime
void ppu::advanceTimerIRQ(int masterClocks, mmu& theMMU, cpu5a22& theCPU)
{
	if (timerIRQCountdown <= 0) return;
	timerIRQCountdown -= masterClocks;
	if ((timerIRQCountdown <= 0) && theMMU.isIrqTriggered()) theCPU.triggerIRQ();
}

bool ppu::step(int masterClocks, mmu& theMMU, cpu5a22& theCPU)
{
	const unsigned int clockBefore = hClock;
	hClock += masterClocks;
	advanceTimerIRQ(masterClocks, theMMU, theCPU);
	checkTimerIRQ(clockBefore, hClock, theMMU, theCPU);

	const unsigned int lineLength = lineMasterClocks();

	if ((hClock >= hdmaStartingPos)&&(hdmaStartedForThisLine==false))
	{
		hdmaStartedForThisLine = true;
		// HDMA transfers happen on the lines 0-224 (0-239 with overscan), never during vblank
		if (scanline < vblankStartScanline) theMMU.executeHDMA();
	}

	// the lines 1-224 (1-239 with overscan) are shown as the rows 0-223 (0-238) of the picture
	if ((hClock >= lineRenderPos) && !lineRenderedForThisLine && (hClock < lineLength))
	{
		lineRenderedForThisLine = true;
		if ((scanline >= 1) && (scanline < vblankStartScanline)) renderScanline(scanline - 1);
	}

	if (hClock >= lineLength)
	{
		scanline += 1;
		hdmaStartedForThisLine = false;
		lineRenderedForThisLine = false;
		hClock -= lineLength;

		// overscan (SETINI bit 2) is checked at the end of line 224: the vblank starts at line 225 or 240
		if (scanline == 225)
		{
			vblankStartScanline = (setini & 0x04) ? 240 : 225;
		}

		// NMI
		if (scanline == vblankStartScanline)
		{
			// all the visible scanlines are rendered: this is the frame to show
			visibleLines = vblankStartScanline - 1;
			memcpy(displayFramebufferHires, screenFramebufferHires, ppuResolutionX * 2 * ppuResolutionY * 2 * 4);

			theMMU.setNMIFlag();
			theMMU.autoJoypadRead();
			// trigger nmi if not blocked
			if (theMMU.isVblankNMIEnabled())
			{
				theCPU.triggerNMI();
			}
			// the OAM address is reloaded at the start of the vblank, but not in forced blank: Jikkyou Power Pro Wrestling 96 turns the
			// screen off at line 224 and the vblank starts between its two OAM DMAs (the second one continues from the address of the first)
			if ((iniDisp & 0x80) == 0) OAMAddr = OAMAddrSave;
		}

		bool frameEnded = false;
		if (scanline >= frameLines())
		{
			scanline = 0;
			mosaicStartLine = 1;
			stat77RangeOver = false;
			stat77TimeOver = false;
			theMMU.clearNMIFlag();
			theMMU.resetHDMA(false);
			frameEnded = true;
			m_stat78 ^= 0x80;	// STAT78 bit 7: interlace field, toggles every frame
		}

		// timer IRQ for the part of the new scanline already elapsed
		checkTimerIRQ(0, hClock, theMMU, theCPU);

		return frameEnded;
	}

	return false;
}

ppu::~ppu()
{
	delete(screenFramebuffer);
	delete(screenFramebufferHires);
	delete(displayFramebufferHires);
	delete(vramViewerBitmap);
	delete(brightnessLookup);
}
