#ifndef SAVESTATE_H
#define SAVESTATE_H

#include <string>
#include "cpu5a22.h"
#include "mmu.h"
#include "ppu.h"
#include "apu.h"

bool saveStateToFile(const std::string& fileName, cpu5a22& theCPU, mmu& theMMU, ppu& thePPU, apu& theAPU, unsigned long int& totCPUCycles, std::string& errorMsg);
bool loadStateFromFile(const std::string& fileName, cpu5a22& theCPU, mmu& theMMU, ppu& thePPU, apu& theAPU, unsigned long int& totCPUCycles, std::string& errorMsg);

#endif
