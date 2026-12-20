/* S-DD1 - data decompression chip (Street Fighter Alpha 2, Star Ocean) */

#ifndef SDD1_H
#define SDD1_H

#include <vector>
#include "stateSerializer.h"

/*
	The cartridge maps its ROM through the S-DD1:
	- 00-3F/80-BF:8000-FFFF  the first 2MB, LoROM (banks 20-3F/A0-BF can be remapped to the first MB by 4805h/4807h bit 7)
	- C0-FF:0000-FFFF        four 1MB windows, C0-CF/D0-DF/E0-EF/F0-FF, each showing the 1MB block of 4804h-4807h
	- 00-3F/80-BF:4800-4807  registers

	4800h enables the decompression on DMA channels, 4801h arms it for the next transfer of each channel (the bit is
	cleared at the end of it). The S-DD1 watches the DMA registers: when an armed channel reads its source address in
	C0-FF (always a fixed address transfer), it gets the bytes decompressed from the data that starts there.
*/
class sdd1
{
public:
	void attach(const std::vector<unsigned char>& romImage);
	void reset();

	// registers 4800h-4807h (adr: the low 16 bits)
	bool isRegister(unsigned short int adr) const { return (adr >= 0x4800) && (adr < 0x4808); }
	unsigned char readRegister(unsigned short int adr) const;
	void writeRegister(unsigned short int adr, unsigned char val);

	// DMA registers 43x2h-43x6h (source address and size) are watched
	void watchDMARegister(unsigned short int adr, unsigned char val);

	// CPU/DMA read of 00-3F/80-BF:8000-FFFF or C0-FF:0000-FFFF (with decompression)
	unsigned char read(unsigned int address);
	// ROM read through the bank windows, address in C0-FF:0000-FFFF
	unsigned char mmcRead(unsigned int address) const;

	void serialize(stateSerializer& s);

private:
	std::vector<unsigned char> rom;
	unsigned int romMask = 0;
	unsigned char romRead(unsigned int offset) const { return rom.empty() ? 0 : rom[offset & romMask]; }

	unsigned char r4800 = 0;	// decompression enabled on DMA channels
	unsigned char r4801 = 0;	// decompression armed for the next transfer of DMA channels
	unsigned char r4804 = 0, r4805 = 1, r4806 = 2, r4807 = 3;	// 1MB ROM blocks of C0-CF, D0-DF, E0-EF, F0-FF

	struct dmaChannel { unsigned int addr = 0; unsigned int size = 0; };
	dmaChannel dma[8];
	bool dmaReady = false;	// the decompressor is initialized for the current transfer

	// decompressor (algorithm by Andreas Naive)
	struct decompressor
	{
		const sdd1* chip = nullptr;

		// input manager
		unsigned int imOffset = 0;
		unsigned int imBitCount = 0;
		unsigned char getCodeWord(unsigned char codeLength);

		// golomb code decoder and bits generators (one per code number)
		void getRunCount(unsigned char codeNumber, unsigned char& mpsCount, bool& lpsIndex);
		struct bitsGenerator { unsigned char mpsCount = 0; bool lpsIndex = false; };
		bitsGenerator bg[8];
		unsigned char bgGetBit(int codeNumber, bool& endOfRun);

		// probability estimation module
		struct contextInfo { unsigned char status = 0; unsigned char mps = 0; };
		contextInfo contexts[32];
		unsigned char pemGetBit(unsigned char context);

		// context model
		unsigned char cmBitplanesInfo = 0, cmContextBitsInfo = 0, cmBitNumber = 0, cmCurrentBitplane = 0;
		unsigned short int cmPreviousBitplaneBits[8] = {};
		unsigned char cmGetBit();

		// output logic
		unsigned char olBitplanesInfo = 0;
		unsigned char olR0 = 0, olR1 = 0, olR2 = 0;

		void init(unsigned int offset);
		unsigned char read();
	};
	decompressor dec;
};

#endif
