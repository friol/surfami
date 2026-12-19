
/* NEC uPD7725 (DSP-1/2/3/4) - surFami */

#include <fstream>
#include <algorithm>
#include "necdsp.h"

bool necdsp::loadFirmware(const std::string& path, std::string& errorMsg)
{
	std::ifstream f(path, std::ios::binary);
	if (!f) { errorMsg = "firmware " + path + " not found"; return false; }

	std::vector<unsigned char> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	if (data.size() != 2048 * 3 + 1024 * 2) { errorMsg = "firmware " + path + " has the wrong size (8192 bytes expected)"; return false; }

	for (int i = 0;i < 2048;i++) programROM[i] = data[i * 3] | (data[i * 3 + 1] << 8) | (data[i * 3 + 2] << 16);
	for (int i = 0;i < 1024;i++) dataROM[i] = (unsigned short int)(data[6144 + i * 2] | (data[6144 + i * 2 + 1] << 8));

	loaded = true;
	reset();
	return true;
}

void necdsp::reset()
{
	instructionsDue = 0.0;
	pc = 0; rp = 0x3ff; dp = 0; sp = 0;
	k = l = m = n = 0;
	a = b = 0;
	flaga = flags(); flagb = flags();
	tr = trb = 0;
	sr = 0; dr = 0; si = so = 0;
	for (auto& s : stack) s = 0;
	for (auto& r : dataRAM) r = 0;
}

// the SNES side of DR: 16 bit transfers (low byte first) unless DRC selects 8 bit
unsigned char necdsp::readDR()
{
	if ((sr & DRC) == 0)
	{
		if ((sr & DRS) == 0) { sr |= DRS; return (unsigned char)dr; }
		sr &= ~(RQM | DRS);
		return (unsigned char)(dr >> 8);
	}
	sr &= ~RQM;
	return (unsigned char)dr;
}

void necdsp::writeDR(unsigned char val)
{
	if ((sr & DRC) == 0)
	{
		if ((sr & DRS) == 0) { sr |= DRS; dr = (dr & 0xff00) | val; return; }
		sr &= ~(RQM | DRS);
		dr = (unsigned short int)((val << 8) | (dr & 0x00ff));
		return;
	}
	sr &= ~RQM;
	dr = (dr & 0xff00) | val;
}

unsigned char necdsp::readSR()
{
	return (unsigned char)(sr >> 8);
}

void necdsp::runFor(double instructions)
{
	if (!loaded) return;

	// after a long time without accesses the DSP is just waiting for the host: no need to run all of it
	instructionsDue = (std::min)(instructionsDue + instructions, 200000.0);
	while (instructionsDue >= 1.0)
	{
		execOne();
		instructionsDue -= 1.0;
	}
}

void necdsp::execOne()
{
	const unsigned int opcode = programROM[pc & 0x7ff];
	pc = (pc + 1) & 0x7ff;

	switch (opcode >> 22)
	{
		case 0: execOp(opcode); break;                                    // OP
		case 1: execOp(opcode); sp = (sp - 1) & 3; pc = stack[sp]; break; // RT: OP, then return
		case 2: execJp(opcode); break;                                    // JP
		case 3: execLd((unsigned short int)(opcode >> 6), opcode & 0x0f); break; // LD: 16 bit immediate
	}

	// the multiplier works on every instruction: M:N = K * L (sign + 30 bit result)
	const int result = (int)k * (int)l;
	m = (short int)(result >> 15);
	n = (short int)(result << 1);
}

void necdsp::execOp(unsigned int opcode)
{
	const unsigned int pselect = (opcode >> 20) & 3;  // ALU P input: RAM, IDB, M, N
	const unsigned int alu = (opcode >> 16) & 15;
	const unsigned int asl = (opcode >> 15) & 1;      // accumulator: A or B
	const unsigned int dpl = (opcode >> 13) & 3;      // DP low: nop, inc, dec, clear
	const unsigned int dphm = (opcode >> 9) & 15;     // DP high: xor mask
	const unsigned int rpdcr = (opcode >> 8) & 1;     // RP decrement
	const unsigned int src = (opcode >> 4) & 15;
	const unsigned int dst = opcode & 15;

	// internal data bus
	unsigned short int idb = 0;
	switch (src)
	{
		case 0: idb = trb; break;
		case 1: idb = a; break;
		case 2: idb = b; break;
		case 3: idb = tr; break;
		case 4: idb = dp; break;
		case 5: idb = rp; break;
		case 6: idb = dataROM[rp & 0x3ff]; break;
		case 7: idb = flaga.s1 ? 0x7fff : 0x8000; break; // SGN
		case 8: idb = dr; sr |= RQM; break;               // DR, requests the host
		case 9: idb = dr; break;                          // DRNF
		case 10: idb = sr; break;
		case 11: idb = si; break;                         // SIM
		case 12: idb = si; break;                         // SIL
		case 13: idb = (unsigned short int)k; break;
		case 14: idb = (unsigned short int)l; break;
		case 15: idb = dataRAM[dp]; break;
	}

	if (alu)
	{
		unsigned short int p = 0;
		switch (pselect)
		{
			case 0: p = dataRAM[dp]; break;
			case 1: p = idb; break;
			case 2: p = (unsigned short int)m; break;
			case 3: p = (unsigned short int)n; break;
		}

		const unsigned short int q = asl ? b : a;
		flags flag = asl ? flagb : flaga;
		const unsigned short int c = (asl ? flaga.c : flagb.c) ? 1 : 0; // carry of the other accumulator
		unsigned short int r = 0;

		switch (alu)
		{
			case 1: r = q | p; break;                                 // OR
			case 2: r = q & p; break;                                 // AND
			case 3: r = q ^ p; break;                                 // XOR
			case 4: r = q - p; break;                                 // SUB
			case 5: r = q + p; break;                                 // ADD
			case 6: r = q - p - c; break;                             // SBB
			case 7: r = q + p + c; break;                             // ADC
			case 8: r = q - 1; p = 1; break;                          // DEC
			case 9: r = q + 1; p = 1; break;                          // INC
			case 10: r = ~q; break;                                   // CMP
			case 11: r = (q >> 1) | (q & 0x8000); break;              // SHR1 (arithmetic)
			case 12: r = (q << 1) | c; break;                         // SHL1
			case 13: r = (q << 2) | 3; break;                         // SHL2
			case 14: r = (q << 4) | 15; break;                        // SHL4
			case 15: r = (q << 8) | (q >> 8); break;                  // XCHG
		}

		flag.s0 = (r & 0x8000) != 0;
		flag.z = (r == 0);

		switch (alu)
		{
			case 1: case 2: case 3: case 10: case 13: case 14: case 15:
				flag.c = false; flag.ov0 = false; flag.ov1 = false;
				break;
			case 4: case 5: case 6: case 7: case 8: case 9:
				if (alu & 1)
				{
					// additions
					flag.ov0 = ((q ^ r) & (p ^ r) & 0x8000) != 0;
					flag.c = (r < q);
				}
				else
				{
					// subtractions
					flag.ov0 = ((q ^ r) & (q ^ p) & 0x8000) != 0;
					flag.c = (r > q);
				}
				if (flag.ov0)
				{
					flag.s1 = flag.ov1 ^ !(r & 0x8000);
					flag.ov1 = !flag.ov1;
				}
				break;
			case 11:
				flag.c = (q & 1) != 0; flag.ov0 = false; flag.ov1 = false;
				break;
			case 12:
				flag.c = (q >> 15) != 0; flag.ov0 = false; flag.ov1 = false;
				break;
		}

		if (asl) { b = r; flagb = flag; }
		else { a = r; flaga = flag; }
	}

	execLd(idb, dst);

	switch (dpl)
	{
		case 1: dp = (dp & 0xf0) | ((dp + 1) & 0x0f); break;
		case 2: dp = (dp & 0xf0) | ((dp - 1) & 0x0f); break;
		case 3: dp &= 0xf0; break;
	}
	dp ^= (unsigned char)(dphm << 4);

	if (rpdcr) rp = (rp - 1) & 0x3ff;
}

void necdsp::execLd(unsigned short int id, unsigned int dst)
{
	switch (dst)
	{
		case 0: break;                                            // @NON
		case 1: a = id; break;
		case 2: b = id; break;
		case 3: tr = id; break;
		case 4: dp = (unsigned char)id; break;
		case 5: rp = id & 0x3ff; break;
		case 6: dr = id; sr |= RQM; break;                        // DR, requests the host
		case 7: sr = (sr & 0x907c) | (id & ~0x907c); break;       // SR: only the bits the program can set
		case 8: so = id; break;                                   // SOL
		case 9: so = id; break;                                   // SOM
		case 10: k = (short int)id; break;
		case 11: k = (short int)id; l = (short int)dataROM[rp & 0x3ff]; break;  // KLR
		case 12: l = (short int)id; k = (short int)dataRAM[(dp | 0x40) & 0xff]; break; // KLM
		case 13: l = (short int)id; break;
		case 14: trb = id; break;
		case 15: dataRAM[dp] = id; break;
	}
}

void necdsp::execJp(unsigned int opcode)
{
	const unsigned int brch = (opcode >> 13) & 0x1ff;
	const unsigned short int na = (opcode >> 2) & 0x7ff;
	bool r = false;

	switch (brch)
	{
		case 0x000: pc = so & 0x7ff; return;                      // JMPSO
		case 0x080: r = !flaga.c; break;                          // JNCA
		case 0x082: r = flaga.c; break;                           // JCA
		case 0x084: r = !flagb.c; break;                          // JNCB
		case 0x086: r = flagb.c; break;                           // JCB
		case 0x088: r = !flaga.z; break;                          // JNZA
		case 0x08a: r = flaga.z; break;                           // JZA
		case 0x08c: r = !flagb.z; break;                          // JNZB
		case 0x08e: r = flagb.z; break;                           // JZB
		case 0x090: r = !flaga.ov0; break;                        // JNOVA0
		case 0x092: r = flaga.ov0; break;                         // JOVA0
		case 0x094: r = !flagb.ov0; break;                        // JNOVB0
		case 0x096: r = flagb.ov0; break;                         // JOVB0
		case 0x098: r = !flaga.ov1; break;                        // JNOVA1
		case 0x09a: r = flaga.ov1; break;                         // JOVA1
		case 0x09c: r = !flagb.ov1; break;                        // JNOVB1
		case 0x09e: r = flagb.ov1; break;                         // JOVB1
		case 0x0a0: r = !flaga.s0; break;                         // JNSA0
		case 0x0a2: r = flaga.s0; break;                          // JSA0
		case 0x0a4: r = !flagb.s0; break;                         // JNSB0
		case 0x0a6: r = flagb.s0; break;                          // JSB0
		case 0x0a8: r = !flaga.s1; break;                         // JNSA1
		case 0x0aa: r = flaga.s1; break;                          // JSA1
		case 0x0ac: r = !flagb.s1; break;                         // JNSB1
		case 0x0ae: r = flagb.s1; break;                          // JSB1
		case 0x0b0: r = (dp & 0x0f) == 0x00; break;               // JDPL0
		case 0x0b1: r = (dp & 0x0f) != 0x00; break;               // JDPLN0
		case 0x0b2: r = (dp & 0x0f) == 0x0f; break;               // JDPLF
		case 0x0b3: r = (dp & 0x0f) != 0x0f; break;               // JDPLNF
		case 0x0b4: r = false; break;                             // JNSIAK (no serial port)
		case 0x0b6: r = true; break;                              // JSIAK
		case 0x0b8: r = false; break;                             // JNSOAK
		case 0x0ba: r = true; break;                              // JSOAK
		case 0x0bc: r = (sr & RQM) == 0; break;                   // JNRQM
		case 0x0be: r = (sr & RQM) != 0; break;                   // JRQM
		case 0x100: pc = na; return;                              // JMP
		case 0x140: stack[sp] = pc; sp = (sp + 1) & 3; pc = na; return; // CALL
	}

	if (r) pc = na;
}

void necdsp::serialize(stateSerializer& s)
{
	s.io(dataRAM);
	s.io(pc); s.io(rp); s.io(dp); s.io(stack); s.io(sp);
	s.io(k); s.io(l); s.io(m); s.io(n); s.io(a); s.io(b);
	s.io(flaga); s.io(flagb);
	s.io(tr); s.io(trb); s.io(sr); s.io(dr); s.io(si); s.io(so);
}
