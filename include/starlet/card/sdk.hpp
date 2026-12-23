#pragma once

#include <chrono>
#include <string>

namespace starlet::card {

// Call before the game starts. CARDInit inserts slot A from the boot disc's region folder; slot B
// stays empty. With an empty saves_dir, or a folder that cannot be created, slot A is empty too.
void initialize_cards(const std::string& saves_dir, int size_mbits = 16);
// Waits for the requests already made. Call it on the exit path. False on timeout.
bool finish_card_writes(std::chrono::milliseconds timeout);

}
