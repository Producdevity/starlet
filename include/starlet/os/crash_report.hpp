#pragma once

#include <cstddef>
#include <cstdint>

namespace starlet::os {

// The report_ functions are async-signal-safe and write to stderr.
void report_text(const char* text);
void report_hex(std::uintptr_t value);

// One line per address: module+offset, plus the function name if the executable keeps .symtab.
void report_frames(const char* label, const std::uintptr_t* addresses, std::size_t count);

// Keeps the last lines of the game's OSReport text, which end a crash report.
void keep_game_message(const char* text);
void report_game_messages();

// Reports a fatal signal under program's name, then ends the process with it. Call once, early in
// main. If a handler installed later (SDL's) raises the signal again, the report still describes the
// original fault.
void install_fatal_signal_report(const char* program);

// Lets a stack overflow on the calling thread be reported. install_fatal_signal_report does this for
// its caller.
void install_signal_stack();

// details gets the fault's ucontext_t after the registers are reported. It must be async-signal-safe.
void set_fault_details(void (*details)(const void* context));

// Hex; "unknown" before install_fatal_signal_report or for an executable without one.
const char* build_id();

}
