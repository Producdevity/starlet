#pragma once

// starlet::ai implements these on starlet::os. A port on its own OS defines them and links starlet::ai_model.

#include "starlet/host/audio_output.hpp"
#include "starlet/sdk/os.h"

#include <string>

namespace starlet::ai::platform {

starlet::sdk::BOOL disable_interrupts();
void restore_interrupts(starlet::sdk::BOOL level);
// Queued for the guest CPU, or run before returning.
void raise_interrupt(void (*handler)());
void* hardware_to_native(starlet::sdk::u32 address, starlet::sdk::u32 bytes);
void before_dma_read(const void* data, starlet::sdk::u32 bytes);
[[noreturn]] void panic(const char* message);
void with_host_allocation(void (*fn)(void*), void* context);

// Closes an earlier output first.
void open_output(unsigned rate, starlet::host::AudioPull pull, void* context);
// No pull runs after it returns.
void close_output();
starlet::host::AudioStats output_stats();
std::string output_device_error();

}
