#ifndef PPU_H
#define PPU_H

#include <vector>
#include <string>
#include "logger.h"
#include "stateSerializer.h"

extern logger glbTheLogger;

class mmu;
class cpu5a22;

struct ppuLayerPriority
{
	int layer; // 0-3 BG1-BG4, 4 OBJ
	int prio;
};

class ppu
{
private:

	unsigned int ppuResolutionX = 256;
	unsigned int ppuResolutionY = 239; // framebuffers size: up to 239 visible lines with overscan
	unsigned int visibleLines = 224;   // visible lines of the last complete frame: 224, or 239 with overscan (SETINI bit 2)

	unsigned char* brightnessLookup;

	int standard = 0; // 0 NTSC, 1 PAL
	int cgramIdx = 0;
	
	unsigned char cgram[512];
	unsigned char palarrLookup[256 * 3];

	unsigned short int vram[0x8000];
	unsigned char OAM[0x220];
	unsigned short int OAMAddr=0;
	unsigned short int OAMAddrSave = 0;
	unsigned char OAM_Lsb = 0;

	unsigned char vmainVRAMAddrIncrMode;
	unsigned char vramAddressLower;
	unsigned char vramAddressUpper;
	unsigned short int vramReadLatch = 0; // prefetch buffer for $2139/$213A reads
	unsigned short int translateVramAddress(unsigned short int adr);

	int bgMode;
	int bgTileBaseAddress=0;
	int mainScreenDesignation=0;
	int subScreenDesignation = 0;
	unsigned char iniDisp = 0x80;
	unsigned char obSel = 0;
	unsigned char screenDisabled = 0;
	unsigned char cgwSel = 0;

	int bgTileMapBaseAddress[4];
	unsigned short int bgScrollX[4];
	unsigned short int bgScrollY[4];
	unsigned char BGSCROLL_L1;
	unsigned char BGSCROLL_L2;

	bool isBgActive[4] = { true,true,true,true };

	// mode se7en
	signed short int m7matrix[8] = { 0,0,0,0,0,0,0,0 };
	int m7prev = 0;
	bool m7largeField;
	bool m7charFill;
	bool m7xFlip;
	bool m7yFlip;
	bool m7extBg;
	int m7startX;
	int m7startY;

	// 

	const int vramViewerXsize = 256;
	const int vramViewerYsize = 256;
	unsigned char* vramViewerBitmap;
	void tileViewerRenderTile2bpp(int px, int py, int tileAddr);
	void tileViewerRenderTile4bpp(int px, int py, int tileAddr);
	void tileViewerRenderTile8bpp(int px, int py, int tileAddr);

	unsigned char coldataColor[3] = { 0,0,0 };
	
	unsigned char bgColorAppo[4][256 * 4];
	unsigned char bgPriorityAppo[4][256];
	bool bgIsTransparentAppo[4][256];
	unsigned char objColorAppo[256 * 4];
	unsigned char objPriorityAppo[256];
	bool objIsTransparentAppo[256];
	unsigned char objPaletteAppo[256];

	unsigned char bgColorAppoHires[4][512 * 4];
	unsigned char bgPriorityAppoHires[4][512];
	bool bgIsTransparentAppoHires[4][512];
	unsigned char objColorAppoHires[512 * 4];
	unsigned char objPriorityAppoHires[512];
	bool objIsTransparentAppoHires[512];

	unsigned char clampAdd(unsigned char a, unsigned char b, bool div2);
	unsigned char clampSub(unsigned char a, unsigned char b, bool div2);
	void mixLayers(int scanlinenum,int screenMode);
	void doColorMath(int maincol, bool canHalve, unsigned char redm, unsigned char greenm, unsigned char bluem,
		unsigned char reds, unsigned char greens, unsigned char blues,
		unsigned char& red, unsigned char& green, unsigned char& blue,
		unsigned char objPalette);
	void upskaleToHires(unsigned int scanlinenn);
	void composeHiresLine(unsigned char* row, unsigned char* row2);

	void resetAppoBuffers();
	void resetAppoBuffersHires();

	unsigned char* screenFramebuffer;
	unsigned char* screenFramebufferHires;
	unsigned char* displayFramebufferHires; // last complete frame, copied at vblank start: what is shown (no tearing)

	void renderBackdrop();
	// evalOnly: only the range/time over evaluation (STAT77 flags), nothing is drawn
	void renderSpritesScanline(int scanlinenum, bool evalOnly = false);
	bool spritesEvaluated = false; // renderSpritesScanline ran for the current line

	void calculateMode7Starts(int y);
	unsigned char getPixelForMode7(int x,int layer,bool priority);
	void renderMode7Scanline(int scanlinenum);

	void buildTilemapMap(unsigned short int tilemapMap[][64], int bgSize, int baseTileAddr, unsigned int rowtobuild);
	void calcOffsetPerTileScroll(unsigned short int bg3word, unsigned short int bg3word2, int bgnum, int& xscroll, int& yscroll);
	int bg3TilemapAddress(int col, int row);

	void setPalarrColor(int idx);

	unsigned int scanline=0;

	unsigned int vblankStartScanline = 0xe1; // right after the visible scanlines: 225 (1-224), or 240 (1-239) with overscan
	unsigned int hdmaStartingPos = 1104;	// HDMA of each line at H=1104 master clocks (dot 276), as on the hardware
	bool hdmaStartedForThisLine = false;
	// the PPU draws a line from about H=88 master clocks (dot 22): the writes before that point (also those early in the
	// same line, as the Super Putty status bar split at the start of line 32) end up in it. Not in the states: they
	// are saved at the start of line 0, which is never drawn
	const unsigned int lineRenderPos = 88;
	bool lineRenderedForThisLine = false;

	bool writeBreakpoint = false;
	bool opvctFlipFlop = false;
	bool oamPriRot = false;

	bool isInsideWindow(int x, unsigned char sel, unsigned char logic);
	void applyWindows(int x, unsigned char& mainHidden, unsigned char& subHidden, bool& insideColorWindow);
	void getLayerOrder(int screenMode, bool bg3Priority, const ppuLayerPriority*& order, int& len);
	int selectTopLayer(int x, const ppuLayerPriority* order, int len, int designation, unsigned char hidden);
	void checkTimerIRQ(unsigned int clockFrom, unsigned int clockTo, mmu& theMMU, cpu5a22& theCPU);
	void advanceTimerIRQ(int masterClocks, mmu& theMMU, cpu5a22& theCPU);
	int timerIRQCountdown = 0;	// clocks before the timer IRQ reaches the CPU, 0: none (not in the save states: a few clocks)

	int windowxpos[2][2] = { {0,0},{0,0} };
	unsigned char windowTMW=0;
	unsigned char windowTSW=0;
	unsigned char w12sel = 0;
	unsigned char w34sel = 0;
	unsigned char wobjsel = 0;
	unsigned char wbglog = 0;
	unsigned char wobjlog = 0;

public:

	unsigned char openBus = 0;			// last value read from the PPU1 registers ($2134-6, $2138-A, $213E)
	unsigned char m_ppu2_open_bus = 0;	// and from the PPU2 ones ($213B-D, $213F)
	unsigned int hClock = 0;	// position in the current line, in master clocks (a dot is 4)

	// a line is 1364 master clocks, except (as on the hardware) line 240 of the odd fields in NTSC without interlace
	// (1360) and line 311 of the odd fields in PAL with interlace (1368)
	unsigned int lineMasterClocks() const
	{
		const bool interlace = (setini & 0x01) != 0;
		const bool oddField = (m_stat78 & 0x80) != 0;
		if ((standard == 0) && !interlace && oddField && (scanline == 240)) return 1360;
		if ((standard == 1) && interlace && oddField && (scanline == 311)) return 1368;
		return 1364;
	}
	// 262 lines NTSC, 312 PAL, one more in the even fields with interlace
	unsigned int frameLines() const
	{
		return ((standard == 0) ? 262u : 312u) + ((((setini & 0x01) != 0) && ((m_stat78 & 0x80) == 0)) ? 1u : 0u);
	}

	bool getWriteBreakpoint() { return writeBreakpoint; }

	ppu();
	void writeRegister(int reg, unsigned char val);
	void setINIDISP(unsigned char val) 
	{ 
		// a write during the first line of the vblank, with the screen already in forced blank, reloads the OAM address
		// (the reload at the start of the vblank is skipped in forced blank)
		if ((iniDisp & 0x80) && (scanline == vblankStartScanline)) OAMAddr = OAMAddrSave;
		iniDisp = val;
		screenDisabled = val & 0x80;
	}
	
	void setOBSEL(unsigned char val) { obSel = val; }
	void writeBgScrollX(int bgId, unsigned char val);
	void writeBgScrollY(int bgId, unsigned char val);
	unsigned char vmDataRead(unsigned int port);

	void writeM7HOFS(unsigned char val);
	void writeM7VOFS(unsigned char val);
	void writeM7Matrix(int mtxparm,unsigned char val);
	void writeM7SEL(unsigned char val);

	void setCGWSEL(unsigned char val) 
	{ 
		cgwSel = val; 
		if (cgwSel & 0x01)
		{
			//glbTheLogger.logMsg("CGWSEL bit 0 direct color");
		}
	}

	unsigned char cgaddsub = 0;
	void setCGADDSUB(unsigned char val)
	{
		cgaddsub = val;
	}

	unsigned char setini = 0;
	void setSETINI(unsigned char val)
	{
		setini = val;
	}

	// 2106h - MOSAIC: bits 7-4 block size - 1, bits 3-0 enable for BG4-BG1
	unsigned char mosaicReg = 0;
	int mosaicStartLine = 1; // the vertical blocks start from here: the first visible line, or the line where 2106h was written
	void writeMosaic(unsigned char val)
	{
		mosaicReg = val;
		mosaicStartLine = scanline + 1; // scanline N renders the line N+1
	}
	bool isMosaicActive(int bgnum) { return ((mosaicReg >> 4) != 0) && (mosaicReg & (1 << bgnum)); }
	int getMosaicLine(int bgnum, int line);
	void applyHorizontalMosaic(int bgnum);

	void writeOAMAddressLow(unsigned char val) 
	{ 
		// the bits not written come from the reload address, not from the current one, that the OAM accesses increment (Death Brade
		// writes only 2102h before its 544 bytes DMA, that leaves the current address in the high table)
		OAMAddrSave = (OAMAddrSave & 0x0200) | (val << 1);
		OAMAddr = OAMAddrSave;
	}
	
	void writeOAMAddressHigh(unsigned char val) 
	{ 
		if (val & 0x80)
		{
			oamPriRot = true;
		}
		else
		{
			oamPriRot = false;
		}

		OAMAddrSave = ((val & 1) << 9) | (OAMAddrSave & 0x01fe);
		OAMAddr = OAMAddrSave;
	}

	void writeOAM(unsigned char val);
	// the high table (200-21F) is mirrored in 220-3FF
	unsigned char readOAM() { const unsigned short int a = OAMAddr; OAMAddr = (OAMAddr + 1) & 0x03ff; return (a & 0x200) ? OAM[0x200 | (a & 0x1f)] : OAM[a]; }
	unsigned char* getOAMPtr() { return OAM; }

	unsigned char cgramRead(unsigned short int offset);

	void writeSubscreenFixedColor(unsigned char val);

	void getPalette(unsigned char* destArr);
	int getCurrentBGMode();
	void tileViewerRenderTiles();

	void renderBGScanline(int bgnum, int bpp, int scanlinenum);
	void renderTileScanline(int bpp, int px, int py, int tileNum, int palId, int bgnum, int xflip, int yflip, int scanlinenum, unsigned char bgpri);
	void renderScanline(int scanlinenum);
	void renderBackdropScanline(int scanlinenum);

	int getVRAMViewerXsize() { return vramViewerXsize; }
	int getVRAMViewerYsize() { return vramViewerYsize; }
	unsigned char* getVRAMViewerBitmap() { return vramViewerBitmap; }

	int getPPUResolutionX() { return ppuResolutionX; }
	int getPPUResolutionY() { return visibleLines; }
	int getPPUMaxResolutionY() { return ppuResolutionY; }
	unsigned char* getPPUFramebuffer() { return screenFramebuffer; }
	unsigned char* getHiresFramebuffer() { return displayFramebufferHires; }

	void toggleBgActive(int bgnum) { isBgActive[bgnum] = !isBgActive[bgnum]; }

	bool step(int masterClocks,mmu& theMMU,cpu5a22& theCPU);
	bool isVBlankActive() { return scanline >= vblankStartScanline; }

	// from the timer IRQ flag to the CPU: 4 clocks to the IRQ line, which must be active before the last cycle of an instruction
	static const int timerIRQToCPU = 10;
	void startTimerIRQ(int clocks) { timerIRQCountdown = clocks; }

	// the V counter as the timer IRQ unit sees it (timerIRQDelay clocks late), elapsed clocks after the current position
	static const unsigned int timerIRQDelay = 6;
	int getTimerIRQScanline(int elapsed)
	{
		const int pos = (int)hClock + elapsed - (int)timerIRQDelay;
		if (pos < 0) return ((scanline == 0) ? (int)frameLines() : (int)scanline) - 1;
		if (pos >= (int)lineMasterClocks()) return ((scanline + 1) >= frameLines()) ? 0 : ((int)scanline + 1);
		return (int)scanline;
	}
	// the vblank starts within "masterClocks" from now (the PPU is advanced after every CPU instruction:
	// the accesses of the current one can already be past the start)
	bool vblankStartsWithin(int masterClocks)
	{
		if ((int)hClock + masterClocks < (int)lineMasterClocks()) return false;
		const unsigned int next = scanline + 1;
		const unsigned int start = (next == 225) ? ((setini & 0x04) ? 240u : 225u) : vblankStartScanline;
		return next == start;
	}
	int getHClock() { return hClock; }	// master clocks into the current line

	std::vector<std::string> getM7Matrix();
	unsigned char getMPY(unsigned int addr);

	unsigned short int* getVRAMPtr() { return vram; }
	unsigned char* getCGRAMPtr() { return cgram; }
	void setStandard(int val)
	{
		standard = val;
	}

	int getCurrentScanline() 
	{ 
		return scanline;
	}

	int getCurrentVideomode()
	{
		return (bgMode & 0x07);
	}

	// the rendering registers in readable form (diagnostics, debugger)
	std::string getStateSummary();

	unsigned char m_stat78 = 0;

	// 213Eh STAT77: more than 32 sprites on a line (range over), more than 34 sprite slivers (time over).
	// Cleared at the start of every frame
	bool stat77RangeOver = false;
	bool stat77TimeOver = false;
	unsigned int spriteRangeOverLines = 0; // lines with too many sprites / slivers so far (tests and diagnostics)
	unsigned int spriteTimeOverLines = 0;
	unsigned char readSTAT77() { return (stat77TimeOver ? 0x80 : 0) | (stat77RangeOver ? 0x40 : 0) | (openBus & 0x10) | 0x01; }

	void powerOn();
	void serialize(stateSerializer& s);

	~ppu();
};

#endif
