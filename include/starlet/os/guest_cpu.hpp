#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>

namespace starlet::sdk {
struct OSThread;
}

namespace starlet::os {

// The console's single CPU: guest threads (OSThread) are fibers on one host thread and run one at a
// time. See docs/OS-and-GX-FIFO.md.

// For host threads. Handlers run in order on the guest CPU, with interrupts disabled.
void raise_interrupt(std::function<void()> handler);

// Makes the calling host thread the guest CPU thread and runs entry as the game's main thread, at
// priority 16. Returns entry's result; other guest threads do not run after that.
int run_main_thread(int (*entry)());

// Guest code only: takes pending interrupts and lets a higher-priority ready thread run. For long
// paths that make no other OS call.
void checkpoint();
bool interrupt_pending();

// Guest code only: waits until an interrupt is pending, then takes it. For game loops that spin on
// a variable an interrupt handler sets.
void wait_for_interrupt();

// Takes interrupts pending for threshold_ms by a signal (SIGURG), as a checkpoint would, once the
// whole guest stack is in code registered with add_guest_code. False except on AArch64 Linux
// without TSan.
bool enable_async_interrupts(unsigned threshold_ms = 20);

// True while an asynchronous interrupt has stopped a guest thread, which may then hold game memory
// in registers. Guest CPU thread only.
bool guest_thread_preempted();

// Registers [begin, end), at most 16 times, as code asynchronous interrupts may stop anywhere. Build
// it with -fno-omit-frame-pointer; it must hold no host lock and must include the threads' entry
// functions. Returns false and logs for a range that holds Starlet's own code.
bool add_guest_code(const void* begin, const void* end);

// Also true on the interrupt thread.
bool on_guest_thread();

bool in_interrupt();

std::size_t guest_thread_count();

// Diagnostics, called with the scheduler locked: 'h' the CPU is handed to a thread, 'g' it resumes,
// 'x' it lets go, 'i' and 'j' around interrupt handlers it takes. Bits 0-6 of value: priority plus
// one, 0 for the interrupt thread. For 'x', bit 7: preempted, bits 8-31: CPU time used, in us.
using SwitchTrace = void (*)(char kind, std::uint32_t value);
void set_switch_trace(SwitchTrace trace);

constexpr const char* guest_cpu_thread_name = "guest-cpu";

// Async-signal-safe. The running guest thread's id: guest_sample_base plus its priority at creation
// plus one, the base itself for the interrupt thread, 0 on other host threads.
constexpr std::uint32_t guest_sample_base = 0x40000000u;
std::uint32_t guest_sample_id();

// Async-signal-safe. Writes a line naming the calling host thread's guest thread, if any.
void report_guest_thread();

}
