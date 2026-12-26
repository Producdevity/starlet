#pragma once

#include <cstddef>
#include <cstdint>

namespace starlet::os {

// The report_ functions are async-signal-safe and write to stderr.
void report_text(const char* text);
void report_hex(std::uintptr_t value);

// Module+offset, plus the function name if the executable keeps .symtab.
void report_frames(const char* label, const std::uintptr_t* addresses, std::size_t count);

// For OSReport text. Its last lines end a crash report.
void keep_game_message(const char* text);
void report_game_messages();

// Reports a fatal signal under program's name, then ends the process with it. Call once, early in main. Also
// works when a handler installed later (SDL's) raises the signal again.
void install_fatal_signal_report(const char* program);

// For each thread whose stack overflows should be reported. install_fatal_signal_report covers its caller.
void install_signal_stack();

// Gets the fault's ucontext_t after the registers are reported. Must be async-signal-safe.
void set_fault_details(void (*details)(const void* context));

// "unknown" before install_fatal_signal_report or without a build ID.
const char* build_id();

}
