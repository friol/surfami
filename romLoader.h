
#ifndef ROMLOADER_H
#define ROMLOADER_H

#include <string>
#include <fstream>
#include <vector>
#include <iomanip>
#include <sstream>

#include "mmu.h"

// the cartridge header of the loaded ROM (File > ROM info)
struct romHeaderInfo
{
	bool valid = false;
	unsigned int headerAddress = 0;		// $7FC0 (LoROM) or $FFC0 (HiROM) in the ROM
	std::string title;
	unsigned char mapMode = 0, chipset = 0, romSizeCode = 0, sramSizeCode = 0, country = 0, developer = 0, version = 0;
	unsigned short int checksum = 0, complement = 0;
	unsigned short int computedChecksum = 0;	// sum of the ROM bytes (the part beyond a power of 2 is repeated)
	size_t romBytes = 0;
};

class romLoader
{
private:

	void checkRomType(std::vector<unsigned char>* romContents, bool& isHirom, int& standard, std::vector<std::string>& loadLog,unsigned int& sramSz);
	std::vector<unsigned char> readFile(std::string& filename,const std::string& archiveEntry,int& error,std::vector<std::string>& loadLog);
	std::string detectCoprocessor(unsigned char chipType, unsigned char customChip, const std::string& title);
	unsigned int superFXRamSize(const std::vector<unsigned char>& romContents, bool isHirom);
	bool loadDSP1(mmu& theMMU, bool isHirom, size_t romSize, std::vector<std::string>& loadLog);

	romHeaderInfo headerInfo;
	void readHeaderInfo(const std::vector<unsigned char>& romContents, bool isHirom);

	std::string coprocessor;   // name of the cartridge coprocessor, empty if none
	bool coprocessorSupported = true;
	std::string lastError;      // why loadRom failed, for the user
	std::vector<unsigned char> fileStart;   // the first bytes of the file, before the copier header is removed

public:

	romLoader();

	// after loadRom: the coprocessor of the cartridge ("" if none) and whether surFami emulates it
	const std::string& getCoprocessor() const { return coprocessor; }
	bool isCoprocessorSupported() const { return coprocessorSupported; }
	// after loadRom failed: why
	const std::string& getLastError() const { return lastError; }
	const romHeaderInfo& getHeaderInfo() const { return headerInfo; }
	// archiveEntry: file to load when romPath is a .zip/.7z archive (empty = first ROM found)
	int loadRom(std::string& romPath,mmu& theMMU,std::vector<std::string>& loadLog, bool& isHirom, int& videoStandard,const std::string& archiveEntry="");
};

#endif
