
/* SuperFX (GSU) - surFami */

#include <algorithm>
#include "superfx.h"

void superfx::attach(const std::vector<unsigned char>& romImage, unsigned char* ramPtr, unsigned int ramSize)
{
	rom = romImage;
	ram = ramPtr;
	ramMask = ramSize - 1;
	reset();
}

void superfx::reset()
{
	st = gsuState();
}

//
// bus and timing
//

// GSU side: 00-3F ROM (LoROM), 40-5F ROM (64K banks), 60-7F RAM
unsigned char superfx::busRead(unsigned int addr)
{
	if (rom.empty()) return 0;
	if ((addr & 0xc00000) == 0x000000) return rom[((((addr & 0x3f0000) >> 1) | (addr & 0x7fff))) % rom.size()];
	if ((addr & 0xe00000) == 0x400000) return rom[(addr & 0x1fffff) % rom.size()];
	if ((addr & 0xe00000) == 0x600000) return ram[addr & ramMask];
	return 0;
}

void superfx::busWrite(unsigned int addr, unsigned char val)
{
	if ((addr & 0xe00000) == 0x600000) ram[addr & ramMask] = val;
}

// the GSU spends clocks: the pending ROM read and RAM write complete when their time has passed
void superfx::step(int clocks)
{
	if (st.romcl)
	{
		st.romcl -= (std::min)(clocks, st.romcl);
		if (st.romcl == 0)
		{
			st.rflag = false;
			st.romdr = busRead((st.rombr << 16) + st.r[14]);
		}
	}

	if (st.ramcl)
	{
		st.ramcl -= (std::min)(clocks, st.ramcl);
		if (st.ramcl == 0) busWrite(0x700000 + (st.rambr << 16) + st.ramar, st.ramdr);
	}

	st.budget -= clocks;
}

// opcodes come from the cache when the address is inside it (CBR..CBR+511), filled 16 bytes at a time
unsigned char superfx::readOpcode(unsigned short int addr)
{
	const unsigned short int offset = (unsigned short int)(addr - st.cbr);
	if (offset < 512)
	{
		if (!st.cacheValid[offset >> 4])
		{
			unsigned int dp = offset & 0xfff0;
			unsigned int sp = (st.pbr << 16) + ((st.cbr + dp) & 0xfff0);
			for (int n = 0;n < 16;n++)
			{
				step(accessCycles());
				st.cache[dp++] = busRead(sp++);
			}
			st.cacheValid[offset >> 4] = true;
		}
		else
		{
			step(st.clsr ? 1 : 2);
		}
		return st.cache[offset];
	}

	if (st.pbr <= 0x5f) syncROMBuffer();
	else syncRAMBuffer();
	step(accessCycles());
	return busRead((st.pbr << 16) | addr);
}

// the opcode in the pipeline is executed while the next byte (at R15) is fetched
unsigned char superfx::peekpipe()
{
	const unsigned char result = st.pipeline;
	st.pipeline = readOpcode(st.r[15]);
	st.r15Modified = false;
	return result;
}

// immediate operands: the byte in the pipeline, the next one is fetched
unsigned char superfx::pipe()
{
	const unsigned char result = st.pipeline;
	st.pipeline = readOpcode(++st.r[15]);
	st.r15Modified = false;
	return result;
}

void superfx::runFor(long long masterClocks)
{
	if (!st.g) { st.budget = 0; return; }

	st.budget += masterClocks;
	while (st.g && (st.budget > 0)) execOne();
	if (!st.g) st.budget = 0;
}

void superfx::execOne()
{
	instruction(peekpipe());

	if (st.r14Modified)
	{
		st.r14Modified = false;
		updateROMBuffer();
	}

	// a write to R15 is a jump (the instruction after it, already in the pipeline, is executed anyway)
	if (st.r15Modified) st.r15Modified = false;
	else st.r[15]++;
}

//
// bitmap (PLOT/RPIX): the RAM at SCBR holds a screen of 8x8 characters, 2/4/8 bpp in the SNES planar format
//

unsigned char superfx::color(unsigned char source) const
{
	if (st.por & 0x04) return (st.colr & 0xf0) | (source >> 4);   // high nibble
	if (st.por & 0x08) return (st.colr & 0xf0) | (source & 0x0f); // freeze high
	return source;
}

// RAM address of the row of the character with the pixel x,y; bpp: bits per pixel of the current mode
unsigned int superfx::pixelAddress(unsigned char x, unsigned char y, unsigned int& bpp) const
{
	// height: 128, 160 or 192 pixels (characters in columns), or OBJ mode (4 blocks of 16x16 characters)
	const unsigned int ht = ((st.scmr & 0x04) ? 1 : 0) | ((st.scmr & 0x20) ? 2 : 0);
	unsigned int cn = 0;
	switch ((st.por & 0x10) ? 3 : ht)
	{
		case 0: cn = ((x & 0xf8) << 1) + ((y & 0xf8) >> 3); break;
		case 1: cn = ((x & 0xf8) << 1) + ((x & 0xf8) >> 1) + ((y & 0xf8) >> 3); break;
		case 2: cn = ((x & 0xf8) << 1) + ((x & 0xf8) << 0) + ((y & 0xf8) >> 3); break;
		case 3: cn = ((y & 0x80) << 2) + ((x & 0x80) << 1) + ((y & 0x78) << 1) + ((x & 0x78) >> 3); break;
	}
	const unsigned int md = st.scmr & 0x03;
	bpp = 2u << (md - (md >> 1)); // 2, 4, 4, 8
	return 0x700000 + (cn * (bpp << 3)) + (st.scbr << 10) + ((y & 0x07) * 2);
}

void superfx::plot(unsigned char x, unsigned char y)
{
	// POR bit 0 off: color 0 is transparent
	if (!(st.por & 0x01))
	{
		if ((st.scmr & 0x03) == 3)
		{
			if (st.por & 0x08) { if ((st.colr & 0x0f) == 0) return; }
			else if (st.colr == 0) return;
		}
		else if ((st.colr & 0x0f) == 0) return;
	}

	unsigned char c = st.colr;
	if ((st.por & 0x02) && ((st.scmr & 0x03) != 3))
	{
		// dither: the two nibbles of COLR in a checkerboard
		if ((x ^ y) & 1) c >>= 4;
		c &= 0x0f;
	}

	// pixels are collected 8 at a time (one character row) before being written
	const unsigned short int offset = (unsigned short int)((y << 5) + (x >> 3));
	if (st.pixel[0].offset != offset)
	{
		flushPixelCache(st.pixel[1]);
		st.pixel[1] = st.pixel[0];
		st.pixel[0].bitpend = 0x00;
		st.pixel[0].offset = offset;
	}

	x = (x & 7) ^ 7;
	st.pixel[0].data[x] = c;
	st.pixel[0].bitpend |= 1 << x;
	if (st.pixel[0].bitpend == 0xff)
	{
		flushPixelCache(st.pixel[1]);
		st.pixel[1] = st.pixel[0];
		st.pixel[0].bitpend = 0x00;
	}
}

unsigned char superfx::rpix(unsigned char x, unsigned char y)
{
	flushPixelCache(st.pixel[1]);
	flushPixelCache(st.pixel[0]);

	unsigned int bpp = 0;
	const unsigned int addr = pixelAddress(x, y, bpp);
	unsigned char data = 0x00;
	x = (x & 7) ^ 7;

	for (unsigned int n = 0;n < bpp;n++)
	{
		const unsigned int byte = ((n >> 1) << 4) + (n & 1); // bitplanes at 0, 1, 16, 17, 32, 33, 48, 49
		step(accessCycles());
		data |= ((busRead(addr + byte) >> x) & 1) << n;
	}

	return data;
}

void superfx::flushPixelCache(pixelCache& cache)
{
	if (cache.bitpend == 0x00) return;

	const unsigned char x = (unsigned char)(cache.offset << 3);
	const unsigned char y = (unsigned char)(cache.offset >> 5);
	unsigned int bpp = 0;
	const unsigned int addr = pixelAddress(x, y, bpp);

	for (unsigned int n = 0;n < bpp;n++)
	{
		const unsigned int byte = ((n >> 1) << 4) + (n & 1);
		unsigned char data = 0x00;
		for (int px = 0;px < 8;px++) data |= ((cache.data[px] >> n) & 1) << px;
		if (cache.bitpend != 0xff)
		{
			// a partial row: the other pixels are read back
			step(accessCycles());
			data &= cache.bitpend;
			data |= busRead(addr + byte) & ~cache.bitpend;
		}
		step(accessCycles());
		busWrite(addr + byte, data);
	}

	cache.bitpend = 0x00;
}

//
// instructions. ALT1/ALT2 prefixes select the variant, FROM/TO/WITH the source and destination registers
//

void superfx::instruction(unsigned char op)
{
	const int n = op & 0x0f;

	switch (op)
	{
		case 0x00:
		{
			// STOP: the IRQ to the CPU (unless masked in CFGR), the pending RAM write and ROM read complete
			if ((st.cfgr & 0x80) == 0) st.irq = true;
			st.g = false;
			st.pipeline = 0x01;
			resetPrefix();
			if (st.ramcl) step(st.ramcl);
			if (st.romcl) step(st.romcl);
			break;
		}
		case 0x01: resetPrefix(); break; // NOP
		case 0x02:
		{
			// CACHE
			if (st.cbr != (st.r[15] & 0xfff0))
			{
				st.cbr = st.r[15] & 0xfff0;
				flushCache();
			}
			resetPrefix();
			break;
		}
		case 0x03:
		{
			// LSR
			const unsigned short int v = sr() >> 1;
			st.cy = (sr() & 1) != 0;
			dr(v); setSZ(v);
			resetPrefix();
			break;
		}
		case 0x04:
		{
			// ROL
			const bool carry = (sr() & 0x8000) != 0;
			const unsigned short int v = (unsigned short int)((sr() << 1) | (st.cy ? 1 : 0));
			dr(v); setSZ(v);
			st.cy = carry;
			resetPrefix();
			break;
		}
		case 0x05: case 0x06: case 0x07: case 0x08: case 0x09: case 0x0a: case 0x0b:
		case 0x0c: case 0x0d: case 0x0e: case 0x0f:
		{
			// BRA, BGE, BLT, BNE, BEQ, BPL, BMI, BCC, BCS, BVC, BVS (one delay slot)
			bool c = true;
			switch (op)
			{
				case 0x06: c = (st.s == st.ov); break;
				case 0x07: c = (st.s != st.ov); break;
				case 0x08: c = !st.z; break;
				case 0x09: c = st.z; break;
				case 0x0a: c = !st.s; break;
				case 0x0b: c = st.s; break;
				case 0x0c: c = !st.cy; break;
				case 0x0d: c = st.cy; break;
				case 0x0e: c = !st.ov; break;
				case 0x0f: c = st.ov; break;
			}
			const signed char d = (signed char)pipe();
			if (c) setR(15, (unsigned short int)(st.r[15] + d));
			break;
		}
		case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: case 0x15: case 0x16: case 0x17:
		case 0x18: case 0x19: case 0x1a: case 0x1b: case 0x1c: case 0x1d: case 0x1e: case 0x1f:
		{
			// TO rn, after WITH: MOVE rn
			if (!st.b) { st.dreg = (unsigned char)n; break; }
			setR(n, sr());
			resetPrefix();
			break;
		}
		case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27:
		case 0x28: case 0x29: case 0x2a: case 0x2b: case 0x2c: case 0x2d: case 0x2e: case 0x2f:
		{
			// WITH rn
			st.sreg = st.dreg = (unsigned char)n;
			st.b = true;
			break;
		}
		case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35:
		case 0x36: case 0x37: case 0x38: case 0x39: case 0x3a: case 0x3b:
		{
			// STW (rn), ALT1: STB (rn)
			st.ramaddr = st.r[n];
			writeRAMBuffer(st.ramaddr, (unsigned char)sr());
			if (!st.alt1) writeRAMBuffer(st.ramaddr ^ 1, (unsigned char)(sr() >> 8));
			resetPrefix();
			break;
		}
		case 0x3c:
		{
			// LOOP
			setR(12, (unsigned short int)(st.r[12] - 1));
			setSZ(st.r[12]);
			if (!st.z) setR(15, st.r[13]);
			resetPrefix();
			break;
		}
		case 0x3d: st.b = false; st.alt1 = true; break;                // ALT1
		case 0x3e: st.b = false; st.alt2 = true; break;                // ALT2
		case 0x3f: st.b = false; st.alt1 = true; st.alt2 = true; break; // ALT3
		case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45:
		case 0x46: case 0x47: case 0x48: case 0x49: case 0x4a: case 0x4b:
		{
			// LDW (rn), ALT1: LDB (rn)
			st.ramaddr = st.r[n];
			unsigned short int data = readRAMBuffer(st.ramaddr);
			if (!st.alt1) data |= readRAMBuffer(st.ramaddr ^ 1) << 8;
			dr(data);
			resetPrefix();
			break;
		}
		case 0x4c:
		{
			// PLOT, ALT1: RPIX
			if (!st.alt1)
			{
				plot((unsigned char)st.r[1], (unsigned char)st.r[2]);
				setR(1, (unsigned short int)(st.r[1] + 1));
			}
			else
			{
				const unsigned short int v = rpix((unsigned char)st.r[1], (unsigned char)st.r[2]);
				dr(v); setSZ(v);
			}
			resetPrefix();
			break;
		}
		case 0x4d:
		{
			// SWAP
			const unsigned short int v = (unsigned short int)((sr() >> 8) | (sr() << 8));
			dr(v); setSZ(v);
			resetPrefix();
			break;
		}
		case 0x4e:
		{
			// COLOR, ALT1: CMODE
			if (!st.alt1) st.colr = color((unsigned char)sr());
			else st.por = (unsigned char)sr();
			resetPrefix();
			break;
		}
		case 0x4f:
		{
			// NOT
			const unsigned short int v = (unsigned short int)~sr();
			dr(v); setSZ(v);
			resetPrefix();
			break;
		}
		case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57:
		case 0x58: case 0x59: case 0x5a: case 0x5b: case 0x5c: case 0x5d: case 0x5e: case 0x5f:
		{
			// ADD rn, ALT1: ADC rn, ALT2: ADD #n, ALT3: ADC #n
			const int operand = st.alt2 ? n : st.r[n];
			const int res = sr() + operand + ((st.alt1 && st.cy) ? 1 : 0);
			st.ov = (~(sr() ^ operand) & (operand ^ res) & 0x8000) != 0;
			st.s = (res & 0x8000) != 0;
			st.cy = res >= 0x10000;
			st.z = (res & 0xffff) == 0;
			dr((unsigned short int)res);
			resetPrefix();
			break;
		}
		case 0x60: case 0x61: case 0x62: case 0x63: case 0x64: case 0x65: case 0x66: case 0x67:
		case 0x68: case 0x69: case 0x6a: case 0x6b: case 0x6c: case 0x6d: case 0x6e: case 0x6f:
		{
			// SUB rn, ALT1: SBC rn, ALT2: SUB #n, ALT3: CMP rn
			const int operand = (!st.alt2 || st.alt1) ? st.r[n] : n;
			const int res = sr() - operand - ((!st.alt2 && st.alt1 && !st.cy) ? 1 : 0);
			st.ov = ((sr() ^ operand) & (sr() ^ res) & 0x8000) != 0;
			st.s = (res & 0x8000) != 0;
			st.cy = res >= 0;
			st.z = (res & 0xffff) == 0;
			if (!st.alt2 || !st.alt1) dr((unsigned short int)res);
			resetPrefix();
			break;
		}
		case 0x70:
		{
			// MERGE
			const unsigned short int v = (st.r[7] & 0xff00) | (st.r[8] >> 8);
			dr(v);
			st.ov = (v & 0xc0c0) != 0;
			st.s = (v & 0x8080) != 0;
			st.cy = (v & 0xe0e0) != 0;
			st.z = (v & 0xf0f0) != 0;
			resetPrefix();
			break;
		}
		case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
		case 0x78: case 0x79: case 0x7a: case 0x7b: case 0x7c: case 0x7d: case 0x7e: case 0x7f:
		{
			// AND rn, ALT1: BIC rn, ALT2: AND #n, ALT3: BIC #n
			const unsigned short int operand = st.alt2 ? (unsigned short int)n : st.r[n];
			const unsigned short int v = sr() & (st.alt1 ? (unsigned short int)~operand : operand);
			dr(v); setSZ(v);
			resetPrefix();
			break;
		}
		case 0x80: case 0x81: case 0x82: case 0x83: case 0x84: case 0x85: case 0x86: case 0x87:
		case 0x88: case 0x89: case 0x8a: case 0x8b: case 0x8c: case 0x8d: case 0x8e: case 0x8f:
		{
			// MULT rn, ALT1: UMULT rn, ALT2: MULT #n, ALT3: UMULT #n (8x8 bit)
			const unsigned short int operand = st.alt2 ? (unsigned short int)n : st.r[n];
			const unsigned short int v = !st.alt1
				? (unsigned short int)((signed char)sr() * (signed char)operand)
				: (unsigned short int)((unsigned char)sr() * (unsigned char)operand);
			dr(v); setSZ(v);
			resetPrefix();
			if (!(st.cfgr & 0x20)) step(st.clsr ? 1 : 2);
			break;
		}
		case 0x90:
		{
			// SBK: stores to the last RAM address used
			writeRAMBuffer(st.ramaddr, (unsigned char)sr());
			writeRAMBuffer(st.ramaddr ^ 1, (unsigned char)(sr() >> 8));
			resetPrefix();
			break;
		}
		case 0x91: case 0x92: case 0x93: case 0x94:
		{
			// LINK #n
			setR(11, (unsigned short int)(st.r[15] + n));
			resetPrefix();
			break;
		}
		case 0x95:
		{
			// SEX
			const unsigned short int v = (unsigned short int)(signed char)sr();
			dr(v); setSZ(v);
			resetPrefix();
			break;
		}
		case 0x96:
		{
			// ASR, ALT1: DIV2 (-1 / 2 = 0)
			st.cy = (sr() & 1) != 0;
			const unsigned short int v = (unsigned short int)(((short int)sr() >> 1) + (st.alt1 ? ((sr() + 1) >> 16) : 0));
			dr(v); setSZ(v);
			resetPrefix();
			break;
		}
		case 0x97:
		{
			// ROR
			const bool carry = (sr() & 1) != 0;
			const unsigned short int v = (unsigned short int)(((st.cy ? 1 : 0) << 15) | (sr() >> 1));
			dr(v); setSZ(v);
			st.cy = carry;
			resetPrefix();
			break;
		}
		case 0x98: case 0x99: case 0x9a: case 0x9b: case 0x9c: case 0x9d:
		{
			// JMP rn, ALT1: LJMP rn (bank in rn, address in the source register)
			if (!st.alt1)
			{
				setR(15, st.r[n]);
			}
			else
			{
				st.pbr = st.r[n] & 0x7f;
				setR(15, sr());
				st.cbr = st.r[15] & 0xfff0;
				flushCache();
			}
			resetPrefix();
			break;
		}
		case 0x9e:
		{
			// LOB
			const unsigned short int v = sr() & 0xff;
			dr(v);
			st.s = (v & 0x80) != 0;
			st.z = (v == 0);
			resetPrefix();
			break;
		}
		case 0x9f:
		{
			// FMULT, ALT1: LMULT (16x16 bit signed, LMULT keeps the low word in R4)
			const unsigned int res = (unsigned int)((short int)sr() * (short int)st.r[6]);
			if (st.alt1) setR(4, (unsigned short int)res);
			dr((unsigned short int)(res >> 16));
			st.s = (res & 0x80000000) != 0;
			st.cy = (res & 0x8000) != 0;
			st.z = (res >> 16) == 0;
			resetPrefix();
			step(((st.cfgr & 0x20) ? 3 : 7) * (st.clsr ? 1 : 2));
			break;
		}
		case 0xa0: case 0xa1: case 0xa2: case 0xa3: case 0xa4: case 0xa5: case 0xa6: case 0xa7:
		case 0xa8: case 0xa9: case 0xaa: case 0xab: case 0xac: case 0xad: case 0xae: case 0xaf:
		{
			// IBT rn,#pp, ALT1: LMS rn,(yy), ALT2: SMS (yy),rn (short address: yy*2)
			if (st.alt1)
			{
				st.ramaddr = (unsigned short int)(pipe() << 1);
				const unsigned char lo = readRAMBuffer(st.ramaddr ^ 0);
				setR(n, (unsigned short int)((readRAMBuffer(st.ramaddr ^ 1) << 8) | lo));
			}
			else if (st.alt2)
			{
				st.ramaddr = (unsigned short int)(pipe() << 1);
				writeRAMBuffer(st.ramaddr ^ 0, (unsigned char)st.r[n]);
				writeRAMBuffer(st.ramaddr ^ 1, (unsigned char)(st.r[n] >> 8));
			}
			else
			{
				setR(n, (unsigned short int)(signed char)pipe());
			}
			resetPrefix();
			break;
		}
		case 0xb0: case 0xb1: case 0xb2: case 0xb3: case 0xb4: case 0xb5: case 0xb6: case 0xb7:
		case 0xb8: case 0xb9: case 0xba: case 0xbb: case 0xbc: case 0xbd: case 0xbe: case 0xbf:
		{
			// FROM rn, after WITH: MOVES rn
			if (!st.b) { st.sreg = (unsigned char)n; break; }
			const unsigned short int v = st.r[n];
			dr(v);
			st.ov = (v & 0x80) != 0;
			setSZ(v);
			resetPrefix();
			break;
		}
		case 0xc0:
		{
			// HIB
			const unsigned short int v = sr() >> 8;
			dr(v);
			st.s = (v & 0x80) != 0;
			st.z = (v == 0);
			resetPrefix();
			break;
		}
		case 0xc1: case 0xc2: case 0xc3: case 0xc4: case 0xc5: case 0xc6: case 0xc7:
		case 0xc8: case 0xc9: case 0xca: case 0xcb: case 0xcc: case 0xcd: case 0xce: case 0xcf:
		{
			// OR rn, ALT1: XOR rn, ALT2: OR #n, ALT3: XOR #n
			const unsigned short int operand = st.alt2 ? (unsigned short int)n : st.r[n];
			const unsigned short int v = st.alt1 ? (sr() ^ operand) : (sr() | operand);
			dr(v); setSZ(v);
			resetPrefix();
			break;
		}
		case 0xd0: case 0xd1: case 0xd2: case 0xd3: case 0xd4: case 0xd5: case 0xd6: case 0xd7:
		case 0xd8: case 0xd9: case 0xda: case 0xdb: case 0xdc: case 0xdd: case 0xde:
		{
			// INC rn
			setR(n, (unsigned short int)(st.r[n] + 1));
			setSZ(st.r[n]);
			resetPrefix();
			break;
		}
		case 0xdf:
		{
			// GETC, ALT2: RAMB, ALT3: ROMB
			if (!st.alt2)
			{
				st.colr = color(readROMBuffer());
			}
			else if (!st.alt1)
			{
				syncRAMBuffer();
				st.rambr = sr() & 0x01;
			}
			else
			{
				syncROMBuffer();
				st.rombr = sr() & 0x7f;
			}
			resetPrefix();
			break;
		}
		case 0xe0: case 0xe1: case 0xe2: case 0xe3: case 0xe4: case 0xe5: case 0xe6: case 0xe7:
		case 0xe8: case 0xe9: case 0xea: case 0xeb: case 0xec: case 0xed: case 0xee:
		{
			// DEC rn
			setR(n, (unsigned short int)(st.r[n] - 1));
			setSZ(st.r[n]);
			resetPrefix();
			break;
		}
		case 0xef:
		{
			// GETB, ALT1: GETBH, ALT2: GETBL, ALT3: GETBS
			switch ((st.alt2 ? 2 : 0) | (st.alt1 ? 1 : 0))
			{
				case 0: dr(readROMBuffer()); break;
				case 1: dr((unsigned short int)((readROMBuffer() << 8) | (sr() & 0xff))); break;
				case 2: dr((unsigned short int)((sr() & 0xff00) | readROMBuffer())); break;
				case 3: dr((unsigned short int)(signed char)readROMBuffer()); break;
			}
			resetPrefix();
			break;
		}
		case 0xf0: case 0xf1: case 0xf2: case 0xf3: case 0xf4: case 0xf5: case 0xf6: case 0xf7:
		case 0xf8: case 0xf9: case 0xfa: case 0xfb: case 0xfc: case 0xfd: case 0xfe: case 0xff:
		{
			// IWT rn,#xx, ALT1: LM rn,(xx), ALT2: SM (xx),rn
			if (st.alt1)
			{
				st.ramaddr = pipe();
				st.ramaddr |= pipe() << 8;
				const unsigned char lo = readRAMBuffer(st.ramaddr ^ 0);
				setR(n, (unsigned short int)((readRAMBuffer(st.ramaddr ^ 1) << 8) | lo));
			}
			else if (st.alt2)
			{
				st.ramaddr = pipe();
				st.ramaddr |= pipe() << 8;
				writeRAMBuffer(st.ramaddr ^ 0, (unsigned char)st.r[n]);
				writeRAMBuffer(st.ramaddr ^ 1, (unsigned char)(st.r[n] >> 8));
			}
			else
			{
				unsigned short int data = pipe();
				data |= pipe() << 8;
				setR(n, data);
			}
			resetPrefix();
			break;
		}
	}
}

//
// CPU side
//

unsigned char superfx::readIO(unsigned short int adr)
{
	adr = 0x3000 | (adr & 0x3ff);

	if ((adr >= 0x3100) && (adr <= 0x32ff)) return st.cache[(adr - 0x3100 + st.cbr) & 511];
	if (adr <= 0x301f) return (unsigned char)(st.r[(adr >> 1) & 15] >> ((adr & 1) << 3));

	switch (adr)
	{
		case 0x3030:
			return (unsigned char)((st.z << 1) | (st.cy << 2) | (st.s << 3) | (st.ov << 4) | (st.g << 5) | (st.rflag << 6));
		case 0x3031:
		{
			// reading the high byte of SFR acknowledges the IRQ
			const unsigned char v = (unsigned char)(((int)st.alt1) | (st.alt2 << 1) | (st.il << 2) | (st.ih << 3) | (st.b << 4) | (st.irq << 7));
			st.irq = false;
			return v;
		}
		case 0x3034: return st.pbr;
		case 0x3036: return st.rombr;
		case 0x303b: return vcr;
		case 0x303c: return st.rambr;
		case 0x303e: return (unsigned char)st.cbr;
		case 0x303f: return (unsigned char)(st.cbr >> 8);
	}
	return 0x00;
}

void superfx::writeIO(unsigned short int adr, unsigned char val)
{
	adr = 0x3000 | (adr & 0x3ff);

	if ((adr >= 0x3100) && (adr <= 0x32ff))
	{
		const unsigned int a = (adr - 0x3100 + st.cbr) & 511;
		st.cache[a] = val;
		if ((a & 15) == 15) st.cacheValid[a >> 4] = true;
		return;
	}

	if (adr <= 0x301f)
	{
		const int r = (adr >> 1) & 15;
		if ((adr & 1) == 0) st.r[r] = (st.r[r] & 0xff00) | val;
		else st.r[r] = (unsigned short int)((val << 8) | (st.r[r] & 0xff));
		if (r == 14) updateROMBuffer();
		// writing the high byte of R15 starts the GSU
		if (adr == 0x301f) st.g = true;
		return;
	}

	switch (adr)
	{
		case 0x3030:
		{
			const bool wasRunning = st.g;
			st.z = (val & 0x02) != 0; st.cy = (val & 0x04) != 0; st.s = (val & 0x08) != 0;
			st.ov = (val & 0x10) != 0; st.g = (val & 0x20) != 0; st.rflag = (val & 0x40) != 0;
			if (wasRunning && !st.g)
			{
				st.cbr = 0x0000;
				flushCache();
			}
			break;
		}
		case 0x3031:
			st.alt1 = (val & 0x01) != 0; st.alt2 = (val & 0x02) != 0; st.il = (val & 0x04) != 0;
			st.ih = (val & 0x08) != 0; st.b = (val & 0x10) != 0; st.irq = (val & 0x80) != 0;
			break;
		case 0x3033: st.bramr = val & 0x01; break;
		case 0x3034: st.pbr = val & 0x7f; flushCache(); break;
		case 0x3037: st.cfgr = val; break;
		case 0x3038: st.scbr = val; break;
		case 0x3039: st.clsr = val & 0x01; break;
		case 0x303a: st.scmr = val; break;
	}
}

unsigned char superfx::cpuReadROM(unsigned int romOffset)
{
	if (st.g && (st.scmr & 0x10))
	{
		static const unsigned char vector[16] = {
			0x00, 0x01, 0x00, 0x01, 0x04, 0x01, 0x00, 0x01,
			0x00, 0x01, 0x08, 0x01, 0x00, 0x01, 0x0c, 0x01,
		};
		return vector[romOffset & 15];
	}
	return rom.empty() ? 0 : rom[romOffset % rom.size()];
}

void superfx::serialize(stateSerializer& s)
{
	s.io(st);
}
