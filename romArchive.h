
#ifndef ROMARCHIVE_H
#define ROMARCHIVE_H

#include <string>
#include <vector>

// ROMs inside .zip or .7z archives

bool isRomArchive(const std::string& path);
bool isRomFileName(const std::string& name);

// lists the files contained in the archive (directories excluded)
bool listArchiveEntries(const std::string& path, std::vector<std::string>& entries, std::string& errorMsg);

// reads a ROM out of the archive.
// If requestedEntry is empty, the first entry with a SNES ROM extension is used (.sfc, .smc, .swc, .fig, .bin); if none is found, the biggest file.
// entryName receives the name of the extracted entry. Returns true on success; on failure errorMsg is filled.
bool readRomFromArchive(const std::string& path, const std::string& requestedEntry, std::vector<unsigned char>& romData, std::string& entryName, std::string& errorMsg);

#endif
