#pragma once

#include <cstddef>
#include <cstdint>

namespace starlet::os::fiber {

struct Context {
    void* sp = nullptr; // Valid while switched out.
    void* tsan = nullptr;
    int error = 0;            // errno
    void* exceptions[2] = {}; // The C++ runtime's caught exceptions.
    bool guest_allocation = true;
    std::uint32_t sample_id = 0;
};

// Other contexts switch back to the calling host thread through it.
void adopt_current(Context& context);

// entry must not return.
void prepare(Context& context, void* stack, std::size_t size, void (*entry)(void*), void* argument, const char* name);

// context must not be the current one or run again.
void release(Context& context);

// Returns when another context switches back to from.
void switch_to(Context& from, Context& to);

// 0 outside guest contexts. Async-signal-safe.
std::uint32_t current_sample_id();

// Returns function's result register and stores the address of its caller's frame record in *frame. function is a
// void* (*)(void*) or an int (*)().
std::uintptr_t call_entry(const void* function, void* argument, void** frame);

// The return address in the frame record of call_entry's callee. Async-signal-safe.
std::uintptr_t entry_return_address();

}
