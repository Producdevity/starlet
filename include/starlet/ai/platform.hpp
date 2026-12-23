#pragma once

// What the AI model needs from the console and the host. starlet::ai implements it on starlet::os; a
// port on its own OS defines it and links starlet::ai_model.

#include "starlet/host/audio_output.hpp"
#include "starlet/sdk/os.h"

#include <string>

namespace starlet::ai::platform {

starlet::sdk::BOOL disable_interrupts();
void restore_interrupts(starlet::sdk::BOOL level);
// Runs handler as the AI interrupt: queued for the guest CPU, or run before returning.
void raise_interrupt(void (*handler)());
void* hardware_to_native(starlet::sdk::u32 address, starlet::sdk::u32 bytes);
void before_dma_read(const void* data, starlet::sdk::u32 bytes);
[[noreturn]] void panic(const char* message);
// Runs fn with allocations from host memory, never a game heap.
void with_host_allocation(void (*fn)(void*), void* context);

// Closes an earlier output first.
void open_output(unsigned rate, starlet::host::AudioPull pull, void* context);
// No pull runs after it returns.
void close_output();
starlet::host::AudioStats output_stats();
std::string output_device_error();

}
