
#include "romLoader.h"
#include "romArchive.h"

romLoader::romLoader()
{
}

std::vector<unsigned char> romLoader::readFile(std::string& filename,const std::string& archiveEntry,int& error,std::vector<std::string>& loadLog)
{
	std::vector<unsigned char> vec;

	error = 0;

	if (isRomArchive(filename))
	{
		std::string entryName, errorMsg;
		if (!readRomFromArchive(filename, archiveEntry, vec, entryName, errorMsg))
		{
			loadLog.push_back("Archive error: " + errorMsg);
			lastError = "Cannot read the archive: " + errorMsg;
			error = 1;
			return vec;
		}
		loadLog.push_back("Reading [" + entryName + "] from archive");
		fileStart.assign(vec.begin(), vec.begin() + (std::min)(vec.size(), (size_t)8));

		// skip the 512 bytes copier header, if present
		if (((vec.size() % 1024) != 0) && (vec.size() > 512))
		{
			vec.erase(vec.begin(), vec.begin() + 512);
		}
		return vec;
	}

	std::ifstream file(filename, std::ios::binary);
	if (!file)
	{
		lastError = "Cannot open the file.";
		error = 1;
		return vec;
	}

	file.unsetf(std::ios::skipws);

	std::streampos fileSize;
	file.seekg(0, std::ios::end);
	fileSize = file.tellg();

	fileStart.resize(8);
	file.seekg(0, std::ios::beg);
	file.read((char*)fileStart.data(), 8);
	fileStart.resize((size_t)file.gcount());
	file.clear();

	// the 512 bytes copier header is there only when the file is larger than it (an empty or tiny file is checked by loadRom)
	if (((fileSize%1024)!=0) && (fileSize > 512))
	//if (strstr(filename.c_str(), ".smc"))
	{
		file.seekg(512, std::ios::beg);
	}
	else
	{
		file.seekg(0, std::ios::beg);
	}

	vec.reserve(fileSize);

	vec.insert(vec.begin(),std::istream_iterator<unsigned char>(file),std::istream_iterator<unsigned char>());

	return vec;
}

/*
Country (also implies PAL/NTSC) (FFD9h)
  00h -  International (eg. SGB)  (any)
  00h J  Japan                    (NTSC)
  01h E  USA and Canada           (NTSC)
  02h P  Europe, Oceania, Asia    (PAL)
  03h W  Sweden/Scandinavia       (PAL)
  04h -  Finland                  (PAL)
  05h -  Denmark                  (PAL)
  06h F  France                   (SECAM, PAL-like 50Hz)
  07h H  Holland                  (PAL)
  08h S  Spain                    (PAL)
  09h D  Germany, Austria, Switz  (PAL)
  0Ah I  Italy                    (PAL)
  0Bh C  China, Hong Kong         (PAL)
  0Ch -  Indonesia                (PAL)
  0Dh K  South Korea              (NTSC) (North Korea would be PAL)
  0Eh A  Common (?)               (?)
  0Fh N  Canada                   (NTSC)
  10h B  Brazil                   (PAL-M, NTSC-like 60Hz)
  11h U  Australia                (PAL)
*/

// cartridge chipset byte ($FFD6): low nibble ROM/RAM/battery/coprocessor, high nibble which coprocessor.
// $Fx chipsets: the custom chip is in $FFBF. The DSP variants share the chipset value, the title tells them apart
std::string romLoader::detectCoprocessor(unsigned char chipType, unsigned char customChip, const std::string& title)
{
	// low nibble 0-2: ROM only, ROM+RAM, ROM+RAM+battery
	if ((chipType & 0x0f) < 3) return "";

	switch (chipType >> 4)
	{
		case 0x0:
			if (title.find("DUNGEON MASTER") != std::string::npos) return "DSP-2";
			if (title.find("TOP GEAR 3000") != std::string::npos || title.find("PLANETS CHAMP TG3000") != std::string::npos) return "DSP-4";
			if (title.find("SD") == 0 && title.find("GX") != std::string::npos) return "DSP-3";
			return "DSP-1";
		case 0x1: return "SuperFX";
		case 0x2: return "OBC-1";
		case 0x3: return "SA-1";
		case 0x4: return "S-DD1";
		case 0x5: return "S-RTC";
		case 0xe: return (chipType == 0xe3) ? "Super Game Boy" : "Satellaview";
		case 0xf:
			switch (customChip)
			{
				case 0x00: return "SPC7110";
				case 0x01: return "ST010/ST011";
				case 0x02: return "ST018";
				case 0x10: return "Cx4";
			}
			return "custom chip";
	}
	return "unknown coprocessor";
}

// DSP-1: the NEC uPD7725 runs its own firmware, which must be in roms/ (like the SPC700 boot ROM)
bool romLoader::loadDSP1(mmu& theMMU, bool isHirom, size_t romSize, std::vector<std::string>& loadLog)
{
	auto dsp = std::make_unique<necdsp>();
	std::string errorMsg;
	if (!dsp->loadFirmware("roms/dsp1b.rom", errorMsg) && !dsp->loadFirmware("roms/dsp1.rom", errorMsg))
	{
		loadLog.push_back("DSP-1 firmware missing: put dsp1b.rom (8192 bytes) in the roms folder");
		return false;
	}

	const int mapping = isHirom ? 3 : ((romSize > 0x100000) ? 2 : 1);
	theMMU.attachDSP(std::move(dsp), mapping);
	loadLog.push_back("DSP-1 firmware loaded");
	return true;
}

// SuperFX cartridge RAM: $FFBD of the extended header (present if $FFDA is $33), 2^n KB. Older games without it
// (Star Fox) get 64K, the most a GSU can address
unsigned int romLoader::superFXRamSize(const std::vector<unsigned char>& romContents, bool isHirom)
{
	const unsigned int base = isHirom ? 0xff00 : 0x7f00;
	if ((romContents.size() > base + 0xff) && (romContents[base + 0xda] == 0x33))
	{
		const unsigned char n = romContents[base + 0xbd];
		if ((n >= 1) && (n <= 6)) return 1024u << n;
	}
	return 0x10000;
}

void romLoader::checkRomType(std::vector<unsigned char>* romContents, bool& isHirom, int& standard, std::vector<std::string>& loadLog, unsigned int& sramSz)
{
	if (romContents->size() <= 0x8000)
	{
		isHirom = false;
		standard = 0;
		return;
	}

	int romAdder = 0;
	// PAL (50 Hz) countries: Europe, Scandinavia, Finland, Denmark, France, Holland, Spain, Germany, Italy, China, Indonesia,
	// Australia. Japan, USA, Korea, Canada and Brazil (PAL-M, 60 Hz) are NTSC
	const int listOfPALCountries[] = {2,3,4,5,6,7,8,9,0x0a,0x0b,0x0c,0x11};

	// check header with sophisticated heuristics
	std::string romnameFromHeader;
	int numAlnumLorom = 0, numAlnumHirom = 0;
	std::string hiromTitle, loromTitle;
	for (unsigned int rampos = 0;rampos < 21;rampos++)
	{
		unsigned char charHi=(*romContents)[0xffc0 + rampos];
		unsigned char charLo=(*romContents)[0xffc0-0x8000 + rampos];
		if (std::isalnum(charHi))
		{
			numAlnumHirom += 1;
			hiromTitle += charHi;
		}

		if (std::isalnum(charLo))
		{
			numAlnumLorom += 1;
			loromTitle += charLo;
		}
	}

	loadLog.push_back("LoRom title:[" + loromTitle + "]");
	loadLog.push_back("HiRom title:["+hiromTitle+"]");

	// score of the two possible headers (LoROM at 7FC0, HiROM at FFC0): checksum and its complement, map mode byte
	// consistent with the position, reset vector in ROM. The readable title only breaks ties (japanese titles
	// in kana have no alphanumeric characters)
	auto headerScore = [&](unsigned int base, bool hirom)
	{
		const std::vector<unsigned char>& r = *romContents;
		int score = 0;
		const unsigned int checksum = r[base + 0x1e] | (r[base + 0x1f] << 8);
		const unsigned int complement = r[base + 0x1c] | (r[base + 0x1d] << 8);
		if ((checksum ^ complement) == 0xffff) score += 4;
		const unsigned char mapMode = r[base + 0x15] & 0xef; // without the FastROM bit
		if (mapMode == (hirom ? 0x21 : 0x20)) score += 2;
		const unsigned int reset = r[base + 0x3c] | (r[base + 0x3d] << 8);
		if (reset >= 0x8000) score += 1;
		return score;
	};
	int loromScore = headerScore(0x7fc0, false);
	int hiromScore = (romContents->size() > 0xffff) ? headerScore(0xffc0, true) : -1;
	if (loromScore == hiromScore)
	{
		if (numAlnumHirom > numAlnumLorom) hiromScore++;
		else loromScore++;
	}
	loadLog.push_back("Header score: LoRom " + std::to_string(loromScore) + ", HiRom " + std::to_string(hiromScore));

	if (hiromScore > loromScore)
	{
		loadLog.push_back("ROM seems HiRom");
		isHirom = true;
	}
	else
	{
		loadLog.push_back("ROM seems LoRom");
		romAdder = -0x8000;
	}

	// rom type from the header
	unsigned char headRomType = (*romContents)[0xffd5 + romAdder];

	std::stringstream strr;
	strr << std::hex << std::setw(2) << std::setfill('0') << (int)headRomType;
	std::string sRomType = strr.str();
	loadLog.push_back("Rom Type:"+sRomType);

	// 0 lorom, 1 hirom
	unsigned char speedMemMap = (*romContents)[0xffd5+ romAdder];
	if ((speedMemMap & 0x0f) == 0)
	{
		loadLog.push_back("Header says it's LoROM");
	}
	else
	{
		loadLog.push_back("Header says it's HiROM");
	}

	// coprocessor in the cartridge (chipset byte, and the custom chip byte for the $Fx chipsets)
	std::string title;
	for (unsigned int i = 0;i < 21;i++) title += (char)(*romContents)[0xffc0 + romAdder + i];
	coprocessor = detectCoprocessor((*romContents)[0xffd6 + romAdder], (*romContents)[0xffbf + romAdder], title);
	if (!coprocessor.empty()) loadLog.push_back("Coprocessor: " + coprocessor);

	// SRAM size
	unsigned char sramSize = (*romContents)[0xffd8 + romAdder];
	// valid codes are small (1 = 2KB ... 7 = 128KB): a bigger value is not a size (e.g. a 256 byte intro whose header bytes
	// are code, $A5): shifting by it would be undefined (on x86 it gave 32KB)
	int iSRAMsize = (sramSize <= 7) ? (1 << sramSize) * 1024 : 0;
	loadLog.push_back("SRAM size:" + std::to_string(iSRAMsize));

	if (iSRAMsize > (1024 * 32)) iSRAMsize = 0;

	// 1024 is not considered sram?
	if (iSRAMsize > 1024)
	{
		sramSz = iSRAMsize;
	}
	else
	{
		sramSz = 0;
	}

	// rom country
	unsigned char romCountry = (*romContents)[0xffd9+ romAdder];
	loadLog.push_back("Standard/Country:" + std::to_string(romCountry));

	for (auto ccode: listOfPALCountries)
	{
		if (romCountry == ccode)
		{
			loadLog.push_back("ROM is PAL");
			standard = 1;
			return;
		}
	}

	loadLog.push_back("ROM is NTSC");
}

// header fields and the checksum computed as the cartridge one: the sum of all the bytes, where a ROM whose size is
// not a power of 2 has its last part repeated up to the next power of 2 (e.g. 3MB = 2MB + 1MB twice)
void romLoader::readHeaderInfo(const std::vector<unsigned char>& romContents, bool isHirom)
{
	headerInfo = romHeaderInfo();
	const unsigned int base = isHirom ? 0xffc0 : 0x7fc0;
	if (romContents.size() < base + 0x40) return;

	headerInfo.valid = true;
	headerInfo.headerAddress = base;
	for (unsigned int i = 0;i < 21;i++)
	{
		const unsigned char c = romContents[base + i];
		headerInfo.title += ((c >= 0x20) && (c < 0x7f)) ? (char)c : '.';
	}
	while (!headerInfo.title.empty() && (headerInfo.title.back() == ' ')) headerInfo.title.pop_back();
	headerInfo.mapMode = romContents[base + 0x15];
	headerInfo.chipset = romContents[base + 0x16];
	headerInfo.romSizeCode = romContents[base + 0x17];
	headerInfo.sramSizeCode = romContents[base + 0x18];
	headerInfo.country = romContents[base + 0x19];
	headerInfo.developer = romContents[base + 0x1a];
	headerInfo.version = romContents[base + 0x1b];
	headerInfo.complement = (unsigned short int)(romContents[base + 0x1c] | (romContents[base + 0x1d] << 8));
	headerInfo.checksum = (unsigned short int)(romContents[base + 0x1e] | (romContents[base + 0x1f] << 8));
	headerInfo.romBytes = romContents.size();

	size_t power = 1;
	while ((power * 2) <= romContents.size()) power *= 2;
	unsigned int sum = 0;
	for (size_t i = 0;i < power;i++) sum += romContents[i];
	const size_t rest = romContents.size() - power;
	if (rest > 0)
	{
		unsigned int restSum = 0;
		for (size_t i = power;i < romContents.size();i++) restSum += romContents[i];
		sum += restSum * (unsigned int)(power / rest);
	}
	headerInfo.computedChecksum = (unsigned short int)sum;
}

// whether a file can be a SNES ROM. Many real ROMs (test cartridges, homebrew, demos, unlicensed games)
// have an empty or made up header, so the only check on the contents is what every ROM needs to start: a reset vector
// in ROM (8000-FFFF) at the end of the LoROM, HiROM or ExHiROM header. Files of other kinds (programs, archives renamed
// .smc) are recognized from their first bytes, to say what they are
static bool looksLikeSnesRom(const std::vector<unsigned char>& r, const std::vector<unsigned char>& fileStart, std::string& reason)
{
	auto startsWith = [&](const char* sig, size_t len) { return (fileStart.size() >= len) && (memcmp(fileStart.data(), sig, len) == 0); };
	if (startsWith("MZ", 2) || startsWith("\x7f" "ELF", 4)) { reason = "The file is a program, not a SNES ROM."; return false; }
	if (startsWith("PK\x03\x04", 4) || startsWith("7z\xbc\xaf\x27\x1c", 6) || startsWith("Rar!", 4))
	{
		reason = "The file is an archive, not a SNES ROM: rename it to .zip or .7z to load the ROM inside it.";
		return false;
	}

	// the smallest cartridges are 32 KB (the header is in the last bytes of the first 32 KB), the largest (ExHiROM) 8 MB
	if (r.empty()) { reason = "The file is empty (0 bytes)."; return false; }
	if (r.size() < 0x8000) { reason = "The file is too small to be a SNES ROM (" + std::to_string(r.size()) + " bytes, at least 32 KB are needed)."; return false; }
	if (r.size() > 0x800000) { reason = "The file is too large to be a SNES ROM (" + std::to_string(r.size() / 1024) + " KB, at most 8 MB)."; return false; }

	auto resetInRom = [&](size_t base) { return (base + 0x40 <= r.size()) && ((r[base + 0x3d] & 0x80) != 0); };
	if (resetInRom(0x7fc0) || resetInRom(0xffc0) || resetInRom(0x40ffc0)) return true;
	reason = "The file doesn't look like a SNES ROM: its reset vector doesn't point to ROM.";
	return false;
}

int romLoader::loadRom(std::string& romPath,mmu& theMMU,std::vector<std::string>& loadLog,bool& isHirom,int& videoStandard,const std::string& archiveEntry)
{
	std::vector<unsigned char> romContents;

	loadLog.push_back("Loading rom [" + romPath+"]");

	int error = 0;
	romContents = readFile(romPath,archiveEntry,error,loadLog);
	if (error != 0)
	{
		if (lastError.empty()) lastError = "Cannot read the file.";
		loadLog.push_back("Error loading rom: " + lastError);
		return 1;
	}

	// what can't be a SNES ROM
	looksLikeSnesRom(romContents, fileStart, lastError);
	if (!lastError.empty())
	{
		loadLog.push_back("Error loading rom: " + lastError);
		return 1;
	}

	loadLog.push_back("ROM was read correctly. Size is " + std::to_string(romContents.size()/1024) + "kb. HiRom: "+std::to_string(isHirom));

	unsigned int sramSize = 0;
	checkRomType(&romContents, isHirom, videoStandard, loadLog,sramSize);
	readHeaderInfo(romContents, isHirom);

	//

	unsigned char* pSnesRAM = theMMU.getInternalRAMPtr();
	unsigned short int filesizeInKb = (unsigned short int)(romContents.size() / 1024);

	if (!isHirom)
	{
		unsigned char bank = 0x80;
		unsigned char shadow_bank = 0x00;
		unsigned char chunks = (unsigned char)(filesizeInKb / 32);
		for (unsigned long int i = 0; i < romContents.size(); i++)
		{
			//	write to all locations that mirror our ROM
			for (unsigned char mirror = 0; mirror < (0x80 / chunks); mirror++)
			{
				//	(Q3-Q4) 32k (0x8000) consecutive chunks to banks 0x80-0xff, upper halfs (0x8000-0xffff)
				if ((bank + (i / 0x8000) + (mirror * chunks)) <= 0xff)
				{
					pSnesRAM[((bank + (i / 0x8000) + (mirror * chunks)) << 16) | 0x8000 + (i % 0x8000)] = romContents[i];
				}

				//	(Q1-Q2) shadowing to banks 0x00-0x7d, except WRAM (bank 0x7e/0x7f)
				if ((shadow_bank + (i / 0x8000) + (mirror * chunks)) < 0x7e)
				{
					pSnesRAM[((shadow_bank + (i / 0x8000) + (mirror * chunks)) << 16) | 0x8000 + (i % 0x8000)] = romContents[i];
				}
			}
		}
	}
	else
	{
		for (unsigned long int i = 0; i < romContents.size(); i++)
		{
			pSnesRAM[0xc00000|i]= romContents[i];
			/*The unused region in banks $40 - 7D will normally be a mirror of $C0 - FD, though there are minor variations.*/
			pSnesRAM[0x400000|i] = romContents[i];
		}

		unsigned int pos = 0;
		for (unsigned int addr = 0;addr < 0x400000;addr++)
		{
			if (pos >= 0x8000)
			{
				pSnesRAM[addr] = pSnesRAM[addr|0xc00000];
			}

			pos++;
			pos %= 0x10000;
		}

		pos = 0;
		for (unsigned int addr = 0x800000;addr < 0xc00000;addr++)
		{
			if (pos >= 0x8000)
			{
				pSnesRAM[addr] = pSnesRAM[addr | 0xc00000];
			}

			pos++;
			pos %= 0x10000;
		}
	}

	// load SRAM, if present
	int romBeg=(int)romPath.find_last_of("/\\")+1;
	std::string romName = romPath.substr(romBeg);
	int pointPos = (int)romName.find_last_of(".");
	std::string onlyRomName = romName.substr(0, pointPos);
	std::string sramFileName = "sram\\" + onlyRomName + ".srm";

	bool hasSram = false;
	std::vector<unsigned char> sramData;
	std::ifstream file(sramFileName, std::ios::binary);
	if (file)
	{
		hasSram = true;
		loadLog.push_back("SRAM found, loading it.");

		file.unsetf(std::ios::skipws);

		std::streampos fileSize;
		file.seekg(0, std::ios::end);
		fileSize = file.tellg();
		file.seekg(0, std::ios::beg);

		sramData.reserve(fileSize);
		sramData.insert(sramData.begin(), std::istream_iterator<unsigned char>(file), std::istream_iterator<unsigned char>());
	}
	else
	{
		if (sramSize > 0)
		{
			loadLog.push_back("Allocating and saving new SRAM");
			hasSram = true;
			// a new battery RAM holds random bytes, as on the hardware
			sramData.resize(sramSize);
			theMMU.fillPowerOnRandom(sramData.data(), sramData.size());
		}
	}

	// SuperFX: the cartridge RAM is the GSU work RAM and the battery backed save RAM, its size in the extended header
	const bool isSuperFX = (coprocessor == "SuperFX");
	if (isSuperFX)
	{
		const unsigned int gsuRamSize = superFXRamSize(romContents, isHirom);
		loadLog.push_back("SuperFX RAM size:" + std::to_string(gsuRamSize));
		sramData.resize(gsuRamSize, 0);
		hasSram = true;
	}

	// cracks and trainers made for the floppy copiers append code to the ROM (larger than its header says) and keep their data
	// in the copier RAM at 70:0000, which was there whatever the header says: The Smurfs by Elitendo reads there the level
	// chosen in its menu. That RAM has no battery: it isn't saved (empty file name)
	if (!hasSram && !isHirom && coprocessor.empty() && (headerInfo.sramSizeCode == 0) && ((headerInfo.mapMode & 0xef) == 0x20) &&
		(headerInfo.romSizeCode <= 13) && (romContents.size() > ((size_t)1024 << headerInfo.romSizeCode)))
	{
		loadLog.push_back("The ROM is larger than its header says: copier RAM at 70:0000");
		hasSram = true;
		sramFileName.clear();
		sramData.resize(0x8000);
		theMMU.fillPowerOnRandom(sramData.data(), sramData.size());
	}

	if (hasSram)
	{
		theMMU.hasSram(sramFileName, (unsigned int)sramData.size());
		theMMU.loadSram(sramData);
	}
	theMMU.setRomSize(romContents.size());

	// coprocessors: DSP-1, SuperFX and S-DD1 are emulated, the game won't work with the others
	if (coprocessor == "DSP-1") coprocessorSupported = loadDSP1(theMMU, isHirom, romContents.size(), loadLog);
	else if (isSuperFX)
	{
		theMMU.attachSuperFX(romContents);
		coprocessorSupported = true;
	}
	else if (coprocessor == "S-DD1")
	{
		theMMU.attachSDD1(romContents);
		coprocessorSupported = true;
	}
	else if (coprocessor == "SA-1")
	{
		theMMU.attachSA1(romContents);
		coprocessorSupported = true;
	}
	else coprocessorSupported = coprocessor.empty();

	// RESET (emulation)	0xFFFC / 0xFFFD
	int loReset = theMMU.read8(0xfffc);
	int hiReset = theMMU.read8(0xfffd);
	int resetVector = loReset | (hiReset << 8);

	std::stringstream strr;
	strr << std::hex << resetVector;
	std::string hexvec(strr.str());

	loadLog.push_back("Reset vector at 0x"+ hexvec);

	loadLog.push_back("Finished loading rom.");
	return 0;
}
