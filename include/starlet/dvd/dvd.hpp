#pragma once

#include <string>
#include <vector>

namespace starlet::dvd {

// An installed disc of the game.
struct Disc {
    std::string sys;                  // the folder of boot.bin and fst.bin
    // Searched in order for each FST path. A later disc usually has the files that differ from the first
    // disc's, then the first disc's root.
    std::vector<std::string> roots;
};

// Starts with discs[0] in the drive and takes the FST's memory from the arena's top. Needs starlet::os
// set up.
void initialize(const std::vector<Disc>& discs);

// An index into the discs.
int current_disc();

}
