/* S-DD1 - data decompression chip. The decompressor follows the algorithm found by Andreas Naive */

#include "sdd1.h"

void sdd1::attach(const std::vector<unsigned char>& romImage)
{
	// the ROM mirrored to a power of 2 size
	unsigned int size = 1;
	while (size < romImage.size()) size <<= 1;
	rom.assign(size, 0);
	for (unsigned int i = 0; i < size; i++) rom[i] = romImage.empty() ? 0 : romImage[i % romImage.size()];
	romMask = size - 1;
	dec.chip = this;
	reset();
}

void sdd1::reset()
{
	r4800 = 0;
	r4801 = 0;
	r4804 = 0;
	r4805 = 1;
	r4806 = 2;
	r4807 = 3;
	for (auto& d : dma) d = dmaChannel();
	dmaReady = false;
}

unsigned char sdd1::readRegister(unsigned short int adr) const
{
	switch (adr)
	{
		case 0x4800: return r4800;
		case 0x4801: return r4801;
		case 0x4804: return r4804;
		case 0x4805: return r4805;
		case 0x4806: return r4806;
		case 0x4807: return r4807;
	}
	return 0;
}

void sdd1::writeRegister(unsigned short int adr, unsigned char val)
{
	switch (adr)
	{
		case 0x4800: r4800 = val; break;
		case 0x4801: r4801 = val; break;
		case 0x4804: r4804 = val & 0x8f; break;
		case 0x4805: r4805 = val & 0x8f; break;
		case 0x4806: r4806 = val & 0x8f; break;
		case 0x4807: r4807 = val & 0x8f; break;
	}
}

void sdd1::watchDMARegister(unsigned short int adr, unsigned char val)
{
	dmaChannel& d = dma[(adr >> 4) & 7];
	switch (adr & 0x0f)
	{
		case 2: d.addr = (d.addr & 0xffff00) | val; break;
		case 3: d.addr = (d.addr & 0xff00ff) | (val << 8); break;
		case 4: d.addr = (d.addr & 0x00ffff) | (val << 16); break;
		case 5: d.size = (d.size & 0xff00) | val; break;
		case 6: d.size = (d.size & 0x00ff) | (val << 8); break;
	}
}

unsigned char sdd1::mmcRead(unsigned int address) const
{
	unsigned char block = 0;
	switch ((address >> 20) & 3)
	{
		case 0: block = r4804; break;
		case 1: block = r4805; break;
		case 2: block = r4806; break;
		case 3: block = r4807; break;
	}
	return romRead(((block & 0x0f) << 20) | (address & 0xfffff));
}

unsigned char sdd1::read(unsigned int address)
{
	const unsigned char bank = (unsigned char)(address >> 16);

	if ((bank & 0x40) == 0)
	{
		// 00-3F/80-BF:8000-FFFF, LoROM. 20-3F (A0-BF) show the first MB again when 4805h (4807h) bit 7 is set
		unsigned int b = bank;
		if (!(b & 0x80) && (b & 0x20) && (r4805 & 0x80)) b &= ~0x20;
		if ((b & 0x80) && (b & 0x20) && (r4807 & 0x80)) b &= ~0x20;
		return romRead(((b & 0x3f) << 15) | (address & 0x7fff));
	}

	// C0-FF: an armed DMA channel reading its source address gets the decompressed data
	const unsigned char active = r4800 & r4801;
	if (active)
	{
		for (int ch = 0; ch < 8; ch++)
		{
			if (!(active & (1 << ch))) continue;
			if ((address & 0xffffff) != dma[ch].addr) continue;

			if (!dmaReady)
			{
				dec.init(address);
				dmaReady = true;
			}
			const unsigned char val = dec.read();
			// the size register counts down; 0 is 65536 bytes
			dma[ch].size = (dma[ch].size - 1) & 0xffff;
			if (dma[ch].size == 0)
			{
				dmaReady = false;
				r4801 &= ~(1 << ch);
			}
			return val;
		}
	}

	return mmcRead(address);
}

void sdd1::serialize(stateSerializer& s)
{
	// the decompressor is only used during a DMA, which never spans a save state: its state isn't saved
	s.io(r4800);
	s.io(r4801);
	s.io(r4804);
	s.io(r4805);
	s.io(r4806);
	s.io(r4807);
	s.io(dma);
	if (s.loading) dmaReady = false;
}

//
// decompressor
//

// input manager: reads the code words from the compressed bit stream
unsigned char sdd1::decompressor::getCodeWord(unsigned char codeLength)
{
	unsigned char codeWord = (unsigned char)(chip->mmcRead(imOffset) << imBitCount);
	imBitCount++;

	if (codeWord & 0x80)
	{
		codeWord |= chip->mmcRead(imOffset + 1) >> (9 - imBitCount);
		imBitCount += codeLength;
	}

	if (imBitCount & 0x08)
	{
		imOffset++;
		imBitCount &= 0x07;
	}

	return codeWord;
}

// golomb code decoder: a code word "1xxx" gives a run of MPS ended by a LPS, "0" a run of 2^codeNumber MPS
void sdd1::decompressor::getRunCount(unsigned char codeNumber, unsigned char& mpsCount, bool& lpsIndex)
{
	// runCount[i]: i has its highest bit at k, the run length is the bit reversal of the k low bits, inverted
	static unsigned char runCount[256];
	static bool tableReady = false;
	if (!tableReady)
	{
		runCount[0] = 0;
		for (int i = 1; i < 256; i++)
		{
			int k = 7;
			while (!(i & (1 << k))) k--;
			const int low = i & ((1 << k) - 1);
			int reversed = 0;
			for (int b = 0; b < k; b++) if (low & (1 << b)) reversed |= 1 << (k - 1 - b);
			runCount[i] = (unsigned char)(((1 << k) - 1) - reversed);
		}
		tableReady = true;
	}

	const unsigned char codeWord = getCodeWord(codeNumber);
	if (codeWord & 0x80)
	{
		lpsIndex = true;
		mpsCount = runCount[codeWord >> (codeNumber ^ 0x07)];
	}
	else
	{
		mpsCount = (unsigned char)(1 << codeNumber);
	}
}

// bits generator of a code number: 0 for every MPS of the run, then 1 for its LPS
unsigned char sdd1::decompressor::bgGetBit(int codeNumber, bool& endOfRun)
{
	bitsGenerator& g = bg[codeNumber];
	if (!(g.mpsCount || g.lpsIndex)) getRunCount((unsigned char)codeNumber, g.mpsCount, g.lpsIndex);

	unsigned char bit;
	if (g.mpsCount)
	{
		bit = 0;
		g.mpsCount--;
	}
	else
	{
		bit = 1;
		g.lpsIndex = false;
	}

	endOfRun = !(g.mpsCount || g.lpsIndex);
	return bit;
}

// probability estimation module: each context has a state, which tells the code number to use
unsigned char sdd1::decompressor::pemGetBit(unsigned char context)
{
	struct state { unsigned char codeNumber, nextIfMps, nextIfLps; };
	static const state evolutionTable[33] = {
		{ 0,25,25 }, { 0, 2, 1 }, { 0, 3, 1 }, { 0, 4, 2 }, { 0, 5, 3 },
		{ 1, 6, 4 }, { 1, 7, 5 }, { 1, 8, 6 }, { 1, 9, 7 }, { 2,10, 8 },
		{ 2,11, 9 }, { 2,12,10 }, { 2,13,11 }, { 3,14,12 }, { 3,15,13 },
		{ 3,16,14 }, { 3,17,15 }, { 4,18,16 }, { 4,19,17 }, { 5,20,18 },
		{ 5,21,19 }, { 6,22,20 }, { 6,23,21 }, { 7,24,22 }, { 7,24,23 },
		{ 0,26, 1 }, { 1,27, 2 }, { 2,28, 4 }, { 3,29, 8 }, { 4,30,12 },
		{ 5,31,16 }, { 6,32,18 }, { 7,24,22 }
	};

	contextInfo& info = contexts[context];
	const unsigned char currentStatus = info.status;
	const unsigned char currentMps = info.mps;
	const state& s = evolutionTable[currentStatus];

	bool endOfRun = false;
	const unsigned char bit = bgGetBit(s.codeNumber, endOfRun);

	if (endOfRun)
	{
		if (bit)
		{
			if (!(currentStatus & 0xfe)) info.mps ^= 0x01;
			info.status = s.nextIfLps;
		}
		else
		{
			info.status = s.nextIfMps;
		}
	}

	return bit ^ currentMps;
}

// context model: the context of a bit is made of its bitplane and of the previous bits of the same bitplane
unsigned char sdd1::decompressor::cmGetBit()
{
	switch (cmBitplanesInfo)
	{
		case 0x00:
			cmCurrentBitplane ^= 0x01;
			break;
		case 0x40:
			cmCurrentBitplane ^= 0x01;
			if (!(cmBitNumber & 0x7f)) cmCurrentBitplane = (cmCurrentBitplane + 2) & 0x07;
			break;
		case 0x80:
			cmCurrentBitplane ^= 0x01;
			if (!(cmBitNumber & 0x7f)) cmCurrentBitplane ^= 0x02;
			break;
		case 0xc0:
			cmCurrentBitplane = cmBitNumber & 0x07;
			break;
	}

	unsigned short int& contextBits = cmPreviousBitplaneBits[cmCurrentBitplane];
	unsigned char currentContext = (cmCurrentBitplane & 0x01) << 4;
	switch (cmContextBitsInfo)
	{
		case 0x00: currentContext |= ((contextBits & 0x01c0) >> 5) | (contextBits & 0x0001); break;
		case 0x10: currentContext |= ((contextBits & 0x0180) >> 5) | (contextBits & 0x0001); break;
		case 0x20: currentContext |= ((contextBits & 0x00c0) >> 5) | (contextBits & 0x0001); break;
		case 0x30: currentContext |= ((contextBits & 0x0180) >> 5) | (contextBits & 0x0003); break;
	}

	const unsigned char bit = pemGetBit(currentContext);
	contextBits = (unsigned short int)((contextBits << 1) | bit);
	cmBitNumber++;
	return bit;
}

void sdd1::decompressor::init(unsigned int offset)
{
	// the first byte: bits 7-6 bitplanes type, bits 5-4 context bits; the stream starts at its bit 3
	imOffset = offset;
	imBitCount = 4;

	for (auto& g : bg) g = bitsGenerator();
	for (auto& c : contexts) c = contextInfo();

	const unsigned char header = chip->mmcRead(offset);
	cmBitplanesInfo = header & 0xc0;
	cmContextBitsInfo = header & 0x30;
	cmBitNumber = 0;
	for (auto& p : cmPreviousBitplaneBits) p = 0;
	switch (cmBitplanesInfo)
	{
		case 0x00: cmCurrentBitplane = 1; break;
		case 0x40: cmCurrentBitplane = 7; break;
		case 0x80: cmCurrentBitplane = 3; break;
		default: cmCurrentBitplane = 0; break;
	}

	olBitplanesInfo = header & 0xc0;
	olR0 = 0x01;
	olR1 = 0;
	olR2 = 0;
}

// output logic: 2 bitplanes interleaved (a byte of each, alternated), or 8 bitplanes (mode 7, a pixel per byte)
unsigned char sdd1::decompressor::read()
{
	if (olBitplanesInfo == 0xc0)
	{
		olR1 = 0;
		for (olR0 = 0x01; olR0; olR0 <<= 1)
		{
			if (cmGetBit()) olR1 |= olR0;
		}
		return olR1;
	}

	if (olR0 == 0)
	{
		olR0 = 0xff;
		return olR2;
	}

	olR1 = 0;
	olR2 = 0;
	for (olR0 = 0x80; olR0; olR0 >>= 1)
	{
		if (cmGetBit()) olR1 |= olR0;
		if (cmGetBit()) olR2 |= olR0;
	}
	return olR1;
}
