
/*

    surFami - headless ROM test
    Runs one ROM from power on with surFami's core (frameRunner: CPU, PPU, APU on the master clock), with an optional
    joypad script, and writes result.json with video/audio hashes and some health data at the given checkpoints,
    plus a BMP screenshot for each checkpoint. run_tests.ps1 compares the results with the recorded baseline.

    usage: surfamiTest <rom> <frames> <checkpoints> <input> <outdir> [zeroram]
        checkpoints: comma separated frame numbers, e.g. "250,700,1500"
        input:       comma separated frame:button:frames, e.g. "300:start:5,500:a:10" ("-" for none)
                     buttons: up down left right a b x y l r start select
        zeroram:     WRAM and new SRAM are zeros at power on, instead of random bytes

    The current directory must contain roms/ipl.rom (SPC700 boot ROM); SRAM files are read/written in its sram folder,
    so the caller runs every test in a fresh directory: the results depend only on the ROM and the input.

*/

#include <cstdio>
#include <cstdint>
#include <cmath>
#include <string>
#include <vector>
#include <sstream>
#include <fstream>
#include <algorithm>
#include "../logger.h"
#include "../ppu.h"
#include "../apu.h"
#include "../mmu.h"
#include "../cpu5a22.h"
#include "../audioSystem.h"
#include "../romLoader.h"
#include "../romArchive.h"
#include "../frameRunner.h"
#include "../saveState.h"

logger glbTheLogger;

// FNV-1a 64 bit
static void fnv1a(uint64_t& h, const void* data, size_t len)
{
	const unsigned char* p = (const unsigned char*)data;
	for (size_t i = 0;i < len;i++) { h ^= p[i]; h *= 1099511628211ULL; }
}

// audio output: hashed and measured instead of played
static uint64_t g_audioHash = 1469598103934665603ULL;
static long long g_samples = 0;
static long long g_nonZero = 0;
static long long g_clipped = 0;
static long long g_firstSound = -1;
static double g_peak = 0;

audioSystem::audioSystem() { sampleRate = 44100; audioSystemInited = true; }
void audioSystem::feedAudiobuf(float l, float r)
{
	const short s[2] = { (short)(l * 32767), (short)(r * 32767) };
	fnv1a(g_audioHash, s, sizeof(s));
	g_samples++;
	const double m = (std::max)(fabs(l), fabs(r));
	if (m > g_peak) g_peak = m;
	if (m > 0.001) { g_nonZero++; if (g_firstSound < 0) g_firstSound = g_samples; }
	if (m >= 0.999) g_clipped++;
}
unsigned int audioSystem::getQueuedFrames() { return 0; }
void audioSystem::flush() {}
audioSystem::~audioSystem() {}

struct inputEvent { int frame; std::string button; int length; };

static std::vector<std::string> split(const std::string& s, char sep)
{
	std::vector<std::string> out;
	std::stringstream ss(s);
	std::string item;
	while (std::getline(ss, item, sep)) if (!item.empty()) out.push_back(item);
	return out;
}

static bool setButton(mmu& theMMU, const std::string& b, bool pressed)
{
	if (b == "up") theMMU.pressUpKey(pressed);
	else if (b == "down") theMMU.pressDownKey(pressed);
	else if (b == "left") theMMU.pressLeftKey(pressed);
	else if (b == "right") theMMU.pressRightKey(pressed);
	else if (b == "a") theMMU.pressAKey(pressed);
	else if (b == "b") theMMU.pressBKey(pressed);
	else if (b == "x") theMMU.pressXKey(pressed);
	else if (b == "y") theMMU.pressYKey(pressed);
	else if (b == "l") theMMU.pressLKey(pressed);
	else if (b == "r") theMMU.pressRKey(pressed);
	else if (b == "start") theMMU.pressStartKey(pressed);
	else if (b == "select") theMMU.pressSelectKey(pressed);
	else return false;
	return true;
}

// 24 bit BMP of the displayed frame (512 x lines*2, the hi-res framebuffer)
static void saveBmp(const std::string& path, const unsigned char* rgba, int w, int h)
{
	const int rowSize = w * 3;
	const int dataSize = rowSize * h;
	unsigned char header[54] = { 'B','M' };
	auto put32 = [&](int pos, uint32_t v) { header[pos] = v & 0xff; header[pos + 1] = (v >> 8) & 0xff; header[pos + 2] = (v >> 16) & 0xff; header[pos + 3] = (v >> 24) & 0xff; };
	put32(2, 54 + dataSize); put32(10, 54); put32(14, 40); put32(18, w); put32(22, h);
	header[26] = 1; header[28] = 24; put32(34, dataSize);

	std::ofstream f(path, std::ios::binary);
	f.write((const char*)header, 54);
	std::vector<unsigned char> row(rowSize);
	for (int y = h - 1;y >= 0;y--)
	{
		for (int x = 0;x < w;x++)
		{
			const unsigned char* p = &rgba[(y * w + x) * 4];
			row[x * 3 + 0] = p[2]; row[x * 3 + 1] = p[1]; row[x * 3 + 2] = p[0];
		}
		f.write((const char*)row.data(), rowSize);
	}
}

static std::string hex64(uint64_t v)
{
	char buf[20];
	snprintf(buf, sizeof(buf), "%016llx", (unsigned long long)v);
	return buf;
}

// byte at a CPU address as the CPU sees it, without side effects (no I/O registers): ROM and RAM only
static unsigned char peek(mmu& theMMU, unsigned int addr)
{
	// WRAM mirror in the low banks is kept at 7E0000
	if ((((addr >> 16) & 0x40) == 0) && ((addr & 0xffff) < 0x2000)) addr = 0x7e0000 | (addr & 0x1fff);
	return theMMU.getInternalRAMPtr()[addr & 0xffffff];
}

static int runDiagnostics(cpu5a22& theCPU, mmu& theMMU, ppu& thePPU, apu& theAPU, audioSystem& theAudioSys)
{
	frameRunner runner;
	const bool spc = getenv("SURFAMI_PROFILE_SPC") != nullptr;
	const int profileFrames = getenv("SURFAMI_PROFILE") ? atoi(getenv("SURFAMI_PROFILE")) : 0;
	const unsigned int traceTarget = getenv("SURFAMI_TRACE") ? (unsigned int)strtoul(getenv("SURFAMI_TRACE"), nullptr, 16) : 0xffffffff;

	struct traceEntry { unsigned int pc; unsigned char op[4]; unsigned short a, x, y, sp, d; unsigned char p, db; };
	std::vector<traceEntry> ring(64);
	size_t ringPos = 0;
	std::vector<std::pair<unsigned int, long long>> hist;
	std::vector<long long> counts(spc ? 0x10000 : 0x1000000, 0);

	int frame = 0;
	long long instructions = 0;
	while ((profileFrames > 0) ? (frame < profileFrames) : (instructions < 500000000LL))
	{
		const unsigned int pc = (theCPU.getPB() << 16) | theCPU.getPC();
		if (pc == traceTarget)
		{
			printf("reached %06x after %lld instructions, frame %d, scanline %d\n", pc, instructions, frame, thePPU.getCurrentScanline());
			for (size_t i = 0; i < ring.size(); i++)
			{
				const traceEntry& e = ring[(ringPos + i) % ring.size()];
				if (e.pc == 0 && e.op[0] == 0) continue;
				printf("%06x: %02x %02x %02x %02x  A=%04x X=%04x Y=%04x SP=%04x D=%04x DB=%02x P=%02x\n", e.pc, e.op[0], e.op[1], e.op[2], e.op[3], e.a, e.x, e.y, e.sp, e.d, e.db, e.p);
			}
			return 0;
		}
		traceEntry& e = ring[ringPos]; ringPos = (ringPos + 1) % ring.size();
		e.pc = pc;
		for (int k = 0; k < 4; k++) e.op[k] = peek(theMMU, (pc & 0xff0000) | ((pc + k) & 0xffff));
		e.a = theCPU.getA(); e.x = theCPU.getX(); e.y = theCPU.getY(); e.sp = theCPU.getSP(); e.d = theCPU.getD(); e.db = theCPU.getDBR(); e.p = theCPU.getP();

		counts[spc ? theAPU.getPC() : pc]++;

		theMMU.startInstructionTiming();
		const int cycs = theCPU.stepOne();
		if (cycs == -1) { printf("CPU stopped at %06x (unknown opcode %02x)\n", pc, e.op[0]); return 1; }
		if (runner.advanceForTest(cycs * 6 + theMMU.getExtraMasterClocks(), theCPU, theMMU, thePPU, theAPU, theAudioSys)) frame++;
		instructions++;
	}

	if (profileFrames == 0) { printf("%06x not reached\n", traceTarget); return 0; }

	for (unsigned int a = 0; a < counts.size(); a++) if (counts[a]) hist.push_back({ a, counts[a] });
	std::sort(hist.begin(), hist.end(), [](const auto& l, const auto& r) { return l.second > r.second; });
	printf("%s hot spots in %d frames (%lld CPU instructions):\n", spc ? "SPC700" : "CPU", frame, instructions);
	for (size_t i = 0; i < hist.size() && i < 24; i++)
	{
		printf("%06x x%-9lld:", hist[i].first, hist[i].second);
		for (int k = 0; k < 4; k++) printf(" %02x", spc ? theAPU.internalRead8((hist[i].first + k) & 0xffff) : peek(theMMU, (hist[i].first & 0xff0000) | ((hist[i].first + k) & 0xffff)));
		printf("\n");
	}
	return 0;
}

int main(int argc, char** argv)
{
	if (argc < 6)
	{
		printf("usage: surfamiTest <rom> <frames> <checkpoints> <input> <outdir> [zeroram]\n");
		return 2;
	}

	std::string romName = argv[1];
	const int frames = atoi(argv[2]);
	std::vector<int> checkpoints;
	for (auto& c : split(argv[3], ',')) checkpoints.push_back(atoi(c.c_str()));
	std::vector<inputEvent> input;
	if (std::string(argv[4]) != "-")
	{
		for (auto& e : split(argv[4], ','))
		{
			auto parts = split(e, ':');
			if (parts.size() != 3) { printf("bad input event: %s\n", e.c_str()); return 2; }
			input.push_back({ atoi(parts[0].c_str()), parts[1], atoi(parts[2].c_str()) });
		}
	}
	const std::string outDir = argv[5];

	std::string error;
	std::ostringstream json;
	json << "{\n  \"rom\": \"" << romName.substr(romName.find_last_of("/\\") + 1) << "\",\n";

	// the same power-on WRAM/SRAM contents at every run
	mmu::ramPowerOnSeed = 0x5eed;
	mmu::ramPowerOnZeros = (argc > 6) && (std::string(argv[6]) == "zeroram");

	ppu thePPU;
	apu theAPU;
	if (!theAPU.isBootRomLoaded()) { printf("roms/ipl.rom not found in the current directory\n"); return 2; }
	theAPU.reset();
	mmu theMMU(thePPU, theAPU);
	cpu5a22 theCPU(&theMMU, false);
	audioSystem theAudioSys;

	// "archive.7z|entry": the ROM inside an archive with more than one ('|' can't appear in Windows file names)
	std::string archiveEntry;
	const size_t bar = romName.find('|');
	if (bar != std::string::npos) { archiveEntry = romName.substr(bar + 1); romName = romName.substr(0, bar); }

	if (getenv("SURFAMI_LIST"))
	{
		std::vector<std::string> entries;
		std::string errorMsg;
		if (!listArchiveEntries(romName, entries, errorMsg)) { printf("%s\n", errorMsg.c_str()); return 2; }
		for (auto& e : entries) printf("%s\n", e.c_str());
		return 0;
	}

	std::vector<std::string> log;
	bool isHiRom = false;
	int standard = 0;
	romLoader rl;
	if (rl.loadRom(romName, theMMU, log, isHiRom, standard, archiveEntry) != 0) { printf("cannot load %s: %s\n", romName.c_str(), rl.getLastError().c_str()); return 2; }
	theMMU.setStandard(standard);
	theMMU.setHiRom(isHiRom);
	audioSystem::setVideoStandard(standard);
	theCPU.reset();
	theMMU.setCPU(theCPU);

	// SURFAMI_LOADSTATE=file: the run starts from a save state of this ROM (diagnostics)
	if (getenv("SURFAMI_LOADSTATE"))
	{
		unsigned long int stateCycles = 0;
		std::string errorMsg;
		if (!loadStateFromFile(getenv("SURFAMI_LOADSTATE"), theCPU, theMMU, thePPU, theAPU, stateCycles, errorMsg)) { printf("cannot load the state: %s\n", errorMsg.c_str()); return 2; }
	}

	// diagnostics (not used by run_tests.ps1):
	// SURFAMI_PROFILE=n      most executed CPU addresses in the first n frames (SURFAMI_PROFILE_SPC=1: SPC700 addresses)
	// SURFAMI_TRACE=addr     last 64 instructions executed before the CPU reaches addr (hex, bank included)
	// SURFAMI_LOADSTATE=file  the run starts from that save state (with SURFAMI_PPUDUMP=1: the PPU registers in it)
	// SURFAMI_ACCESSCHECK=n: for n frames, the opcodes whose memory accesses exceed their cycles (impossible on the
	// hardware: too many emulated accesses, or too few cycles)
	if (getenv("SURFAMI_ACCESSCHECK"))
	{
		const int checkFrames = atoi(getenv("SURFAMI_ACCESSCHECK"));
		struct opStats { long long count = 0, over = 0; int maxOver = 0; int exampleCycles = 0, exampleAccesses = 0; unsigned char mFlag = 0, xFlag = 0; unsigned int examplePC = 0; };
		std::vector<opStats> stats(256);
		frameRunner checker;
		int frame = 0;
		while (frame < checkFrames)
		{
			const unsigned int pc = (theCPU.getPB() << 16) | theCPU.getPC();
			const unsigned char op = peek(theMMU, pc);
			const unsigned char p = theCPU.getP();
			theMMU.startInstructionTiming();
			const int cycs = theCPU.stepOne();
			if (cycs == -1) { printf("CPU stopped at %06x\n", pc); return 1; }
			const int accesses = theMMU.getAccessCount();
			opStats& s = stats[op];
			s.count++;
			if (accesses > cycs)
			{
				s.over++;
				if (accesses - cycs > s.maxOver) { s.maxOver = accesses - cycs; s.exampleCycles = cycs; s.exampleAccesses = accesses; s.mFlag = (p >> 5) & 1; s.xFlag = (p >> 4) & 1; s.examplePC = pc; }
			}
			if (checker.advanceForTest(cycs * 6 + theMMU.getExtraMasterClocks(), theCPU, theMMU, thePPU, theAPU, theAudioSys)) frame++;
		}
		for (int op = 0; op < 256; op++)
		{
			const opStats& s = stats[op];
			if (s.over) printf("opcode %02x: %lld of %lld executions with more accesses than cycles (e.g. %d cycles, %d accesses, M=%d X=%d, at %06x)\n",
				op, s.over, s.count, s.exampleCycles, s.exampleAccesses, s.mFlag, s.xFlag, s.examplePC);
		}
		return 0;
	}

	if (getenv("SURFAMI_PROFILE") || getenv("SURFAMI_TRACE"))
	{
		for (auto& l : log) printf("load: %s\n", l.c_str());
		return runDiagnostics(theCPU, theMMU, thePPU, theAPU, theAudioSys);
	}

	json << "  \"standard\": \"" << (standard ? "PAL" : "NTSC") << "\",\n  \"checkpoints\": [\n";

	frameRunner runner;
	if (getenv("SURFAMI_LOADSTATE")) runner.stateLoaded(); // as in the run the state was saved in
	unsigned long int totCPUCycles = 0;
	unsigned int minSP = 0xffff;
	bool firstCheckpoint = true;

	for (int f = 1;f <= frames;f++)
	{
		for (auto& e : input)
		{
			if (f == e.frame && !setButton(theMMU, e.button, true)) { printf("unknown button: %s\n", e.button.c_str()); return 2; }
			if (f == e.frame + e.length) setButton(theMMU, e.button, false);
		}

		if (!runner.runFrame(theCPU, theMMU, thePPU, theAPU, theAudioSys, totCPUCycles))
		{
			// unknown opcode: the test ends here, with the error in the result
			char buf[96];
			snprintf(buf, sizeof(buf), "CPU stopped at frame %d, PC %02x:%04x", f, theCPU.getPB(), theCPU.getPC());
			error = buf;
			break;
		}
		minSP = (std::min)(minSP, (unsigned int)theCPU.getSP());

		if (std::find(checkpoints.begin(), checkpoints.end(), f) != checkpoints.end())
		{
			const int lines = thePPU.getPPUResolutionY();
			const unsigned char* fb = thePPU.getHiresFramebuffer();
			uint64_t videoHash = 1469598103934665603ULL;
			fnv1a(videoHash, fb, (size_t)512 * lines * 2 * 4);

			const std::string shot = "frame" + std::to_string(f) + ".bmp";
			saveBmp(outDir + "/" + shot, fb, 512, lines * 2);

			char stats[256];
			snprintf(stats, sizeof(stats), "\"samples\": %lld, \"nonZeroSamples\": %lld, \"clippedSamples\": %lld, \"firstSoundSample\": %lld, \"peak\": %.4f",
				g_samples, g_nonZero, g_clipped, g_firstSound, g_peak);

			json << (firstCheckpoint ? "" : ",\n") << "    { \"frame\": " << f << ", \"lines\": " << lines
				<< ", \"video\": \"" << hex64(videoHash) << "\", \"audio\": \"" << hex64(g_audioHash) << "\", "
				<< stats << ", \"minSP\": " << minSP
				<< ", \"spriteRangeOverLines\": " << thePPU.spriteRangeOverLines << ", \"spriteTimeOverLines\": " << thePPU.spriteTimeOverLines
				<< ", \"screenshot\": \"" << shot << "\" }";
			firstCheckpoint = false;
		}
	}

	// SURFAMI_PPUDUMP=1: the PPU registers at the end of the run
	if (getenv("SURFAMI_PPUDUMP")) printf("%s", thePPU.getStateSummary().c_str());

	json << "\n  ],\n  \"error\": \"" << error << "\"\n}\n";
	std::ofstream(outDir + "/result.json") << json.str();
	printf("%s\n", error.empty() ? "ok" : error.c_str());
	return error.empty() ? 0 : 1;
}
