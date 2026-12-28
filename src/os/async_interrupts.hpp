#pragma once

#include <signal.h>
#include <sys/types.h>

#include <cstdint>

namespace starlet::os::async {

// Ignored by default, so a stray one is harmless.
constexpr int interrupt_signal = SIGURG;

struct Interruptee {
    const char* refusal = nullptr;  // Null when it can take interrupts now.
    const char* name = nullptr;     // Null outside guest threads.
    std::uintptr_t stack_low = 0, stack_high = 0;
    std::uintptr_t entry_frame = 0;  // From fiber::call_entry.
};
extern const char* const nothing_pending;
// Async-signal-safe; guest CPU thread only.
Interruptee interruptee();

// May hand the CPU to a better thread.
void take_interrupts();

// Starts recording pending_since.
void track_pending();
// CLOCK_MONOTONIC nanoseconds; 0 when none are pending.
std::uint64_t pending_since();

// 0 unless run_main_thread is running.
pid_t guest_cpu_thread();

std::uint64_t now_ns();

}
