#pragma once

#include "starlet/sdk/nand.h"

namespace starlet::nand {

struct Hooks {
    // For a port whose callbacks run as interrupts. Null: the worker calls the callback.
    void (*complete)(sdk::NANDCallback callback, sdk::s32 result, sdk::NANDCommandBlock* block) = nullptr;
    // Called around every section that holds the service's lock, so a port can defer thread cancellation.
    // Set both or neither.
    void (*enter)() = nullptr;
    void (*leave)() = nullptr;
};

// directory must exist.
void start(const char* directory, const Hooks& hooks = {});
// Runs the queued requests first. Call it with no other thread inside a NAND call, never from a callback.
void stop() noexcept;

} // namespace starlet::nand
