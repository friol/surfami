
#ifndef ROMLOADER_H
#define ROMLOADER_H

#include <string>
#include <fstream>
#include <vector>
#include <iomanip>
#include <sstream>

#include "mmu.h"

class romLoader
{
private:

	void checkRomType(std::vector<unsigned char>* romContents, bool& isHirom, int& standard, std::vector<std::string>& loadLog,unsigned int& sramSz);
	std::vector<unsigned char> readFile(std::string& filename,const std::string& archiveEntry,int& error,std::vector<std::string>& loadLog);

public:

	romLoader();
	// archiveEntry: file to load when romPath is a .zip/.7z archive (empty = first ROM found)
	int loadRom(std::string& romPath,mmu& theMMU,std::vector<std::string>& loadLog, bool& isHirom, int& videoStandard,const std::string& archiveEntry="");
};

#endif
