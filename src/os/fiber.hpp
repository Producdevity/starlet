#pragma once

#include <cstddef>
#include <cstdint>

namespace starlet::os::fiber {

// A user-mode execution context, with the thread-local state that must follow it.
struct Context {
    void* sp = nullptr;  // Valid while switched out.
    void* tsan = nullptr;
    int error = 0;  // errno
    void* exceptions[2] = {};  // The C++ runtime's caught-exception chain.
    bool guest_allocation = true;
    std::uint32_t sample_id = 0;
};

// The calling host thread's own context, which other contexts switch back to.
void adopt_current(Context& context);

// The first switch to context runs entry(argument) on the stack. entry must not return.
void prepare(Context& context, void* stack, std::size_t size, void (*entry)(void*), void* argument, const char* name);

// context must not be the current one and must not run again.
void release(Context& context);

// Returns when another context switches back to from.
void switch_to(Context& from, Context& to);

// 0 outside guest contexts. Async-signal-safe.
std::uint32_t current_sample_id();

// Calls function(argument) and returns its result register. Stores the address of the frame record
// it calls from to *frame first. function is a void* (*)(void*) or an int (*)().
std::uintptr_t call_entry(const void* function, void* argument, void** frame);

// The return address in the frame record of call_entry's callee. Async-signal-safe.
std::uintptr_t entry_return_address();

}
