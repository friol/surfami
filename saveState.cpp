/* surFami - save states */

#include <fstream>
#include <filesystem>
#include "saveState.h"
#include "thirdparty/miniz/miniz.h"

// file layout: stateFileHeader, then the zlib-compressed state
// bump the version every time a serialize() changes
static const unsigned int stateFileVersion = 8;

struct stateFileHeader
{
	char magic[4];
	unsigned int version;
	unsigned int romCrc;
	unsigned int rawSize;
};

// identifies the loaded ROM: bank 0 upper half (holds the header and the vectors, both for LoROM and HiROM)
static unsigned int getRomCrc(mmu& theMMU)
{
	return (unsigned int)mz_crc32(MZ_CRC32_INIT, theMMU.getInternalRAMPtr() + 0x8000, 0x8000);
}

static void serializeMachine(stateSerializer& s, cpu5a22& theCPU, mmu& theMMU, ppu& thePPU, apu& theAPU, unsigned long int& totCPUCycles)
{
	theCPU.serialize(s);
	theMMU.serialize(s);
	thePPU.serialize(s);
	theAPU.serialize(s);
	s.io(totCPUCycles);
}

bool isStateFileCompatible(const std::string& fileName)
{
	std::ifstream fin(fileName, std::ios::binary);
	stateFileHeader header;
	if (!fin.read((char*)&header, sizeof(header))) return false;
	return (memcmp(header.magic, "SFST", 4) == 0) && (header.version == stateFileVersion);
}

bool saveStateToFile(const std::string& fileName, cpu5a22& theCPU, mmu& theMMU, ppu& thePPU, apu& theAPU, unsigned long int& totCPUCycles, std::string& errorMsg)
{
	stateSerializer s;
	serializeMachine(s, theCPU, theMMU, thePPU, theAPU, totCPUCycles);
	std::vector<unsigned char>& raw = s.getBuffer();

	mz_ulong compressedSize = mz_compressBound((mz_ulong)raw.size());
	std::vector<unsigned char> compressed(compressedSize);
	if (mz_compress(compressed.data(), &compressedSize, raw.data(), (mz_ulong)raw.size()) != MZ_OK)
	{
		errorMsg = "compression error";
		return false;
	}

	stateFileHeader header = { { 'S','F','S','T' }, stateFileVersion, getRomCrc(theMMU), (unsigned int)raw.size() };

	std::error_code ec;
	std::filesystem::path dir = std::filesystem::path(fileName).parent_path();
	if (!dir.empty()) std::filesystem::create_directories(dir, ec);

	std::ofstream fout(fileName, std::ios::binary);
	if (!fout)
	{
		errorMsg = "unable to write " + fileName;
		return false;
	}
	fout.write((const char*)&header, sizeof(header));
	fout.write((const char*)compressed.data(), compressedSize);
	if (!fout)
	{
		errorMsg = "error writing " + fileName;
		return false;
	}

	return true;
}

bool loadStateFromFile(const std::string& fileName, cpu5a22& theCPU, mmu& theMMU, ppu& thePPU, apu& theAPU, unsigned long int& totCPUCycles, std::string& errorMsg)
{
	std::ifstream fin(fileName, std::ios::binary);
	if (!fin)
	{
		errorMsg = "no state in " + fileName;
		return false;
	}

	std::vector<unsigned char> fileData((std::istreambuf_iterator<char>(fin)), std::istreambuf_iterator<char>());
	if (fileData.size() < sizeof(stateFileHeader))
	{
		errorMsg = "state file is too short";
		return false;
	}

	stateFileHeader header;
	memcpy(&header, fileData.data(), sizeof(header));
	if (memcmp(header.magic, "SFST", 4) != 0)
	{
		errorMsg = "not a surFami state file";
		return false;
	}
	if (header.version != stateFileVersion)
	{
		errorMsg = "state was saved by a different surFami version";
		return false;
	}
	if (header.romCrc != getRomCrc(theMMU))
	{
		errorMsg = "state belongs to a different ROM";
		return false;
	}

	std::vector<unsigned char> raw(header.rawSize);
	mz_ulong rawSize = header.rawSize;
	if ((mz_uncompress(raw.data(), &rawSize, fileData.data() + sizeof(header), (mz_ulong)(fileData.size() - sizeof(header))) != MZ_OK) || (rawSize != header.rawSize))
	{
		errorMsg = "state file is corrupted";
		return false;
	}

	// keep the current state, to go back to it if the file doesn't match what serialize() expects
	stateSerializer backup;
	serializeMachine(backup, theCPU, theMMU, thePPU, theAPU, totCPUCycles);

	stateSerializer s(raw);
	serializeMachine(s, theCPU, theMMU, thePPU, theAPU, totCPUCycles);
	if (s.hasError() || !s.isAtEnd())
	{
		stateSerializer restore(backup.getBuffer());
		serializeMachine(restore, theCPU, theMMU, thePPU, theAPU, totCPUCycles);
		errorMsg = "state file doesn't match this surFami version";
		return false;
	}

	return true;
}
