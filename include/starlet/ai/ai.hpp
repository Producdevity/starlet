#pragma once

#include "starlet/host/audio_output.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

namespace starlet::ai {

// The audio interface DMA, played by starlet::host::AudioOutput (docs/SDK-services.md).

// The device rate for an AI sample-rate selector: the console's 32028.5 or 48043 Hz, rounded.
unsigned output_rate(std::uint32_t selector);

// AIInitDMA with a host pointer. The block is native s16 stereo, right channel first, 32-byte aligned
// and a multiple of 32 bytes; it is copied when programmed.
void init_dma(const void* data, std::uint32_t bytes);
// start_address is what AIGetDMAStartAddr returns.
void init_dma(const void* data, std::uint32_t bytes, std::uint32_t start_address);

// The model behind the SDK's AI functions (ai_sdk.cpp).
using DmaCallback = void (*)();
void initialize();
bool initialized();
void reset();
DmaCallback register_dma_callback(DmaCallback);
void start_dma();
void stop_dma();
bool dma_running();
std::uint32_t dma_start_address();
std::uint32_t dma_length();
std::uint32_t dma_bytes_left();
std::uint32_t sample_rate_selector();
void set_sample_rate(std::uint32_t selector);
// No callback runs after it returns. AIInit opens the output again.
void shutdown();

// On, blocks that finish before the guest takes the AI interrupt raise no other, as on the console; a
// JASystem game's message queue overflows on a long stall otherwise. Off (the default), each block
// queues its own, which the AX mixer relies on to catch up.
void latch_interrupts(bool on);

// Records what the DMA plays to a 16-bit stereo WAV at the AI rate. Call before AIInit.
void set_capture(const char* path);

struct Stats {
    bool running = false;
    unsigned sample_rate = 0;
    std::uint64_t frames = 0;       // frames played while the DMA ran
    std::uint64_t completions = 0;  // blocks finished
    std::uint64_t waits = 0;        // blocks that found nothing newly programmed
    std::uint64_t repeats = 0;      // of those, the ones that replayed the previous block
    std::uint64_t wait_us = 0;
    starlet::host::AudioStats output;
};
Stats stats();
// Empty while a device is open.
std::string device_error();

}
