#pragma once

#include <chrono>
#include <string>

namespace starlet::card {

// Call before the game starts. Slot B stays empty; so does slot A without a usable saves_dir.
void initialize_cards(const std::string& saves_dir, int size_mbits = 16);
// Waits for the requests already made. Call it on the exit path. False on timeout.
bool finish_card_writes(std::chrono::milliseconds timeout);

}
