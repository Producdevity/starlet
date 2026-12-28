#pragma once

#include <string>
#include <vector>

namespace starlet::dvd {

struct Disc {
    std::string sys;                  // the folder of boot.bin and fst.bin
    // Searched in order for each FST path. A later disc usually lists its own files first, then the first disc's.
    std::vector<std::string> roots;
};

// Starts with discs[0] in the drive and takes the FST's memory from the arena's top.
void initialize(const std::vector<Disc>& discs);

int current_disc();

}
