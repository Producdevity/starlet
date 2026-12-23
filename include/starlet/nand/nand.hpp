#pragma once

#include "starlet/sdk/nand.h"

namespace starlet::nand {

struct Hooks {
    // Calls the callback, for a port whose callbacks run as interrupts. Null: the worker calls it.
    void (*complete)(sdk::NANDCallback callback, sdk::s32 result, sdk::NANDCommandBlock* block) = nullptr;
    // Around every section that holds the service's lock, so a port can defer thread cancellation
    // there. Both or neither.
    void (*enter)() = nullptr;
    void (*leave)() = nullptr;
};

// directory must exist. Throws std::logic_error when already started, std::runtime_error when the
// folder cannot be used.
void start(const char* directory, const Hooks& hooks = {});
// Runs the queued requests and their callbacks first. Call with no other thread inside a NAND call,
// never from a callback.
void stop() noexcept;

} // namespace starlet::nand
