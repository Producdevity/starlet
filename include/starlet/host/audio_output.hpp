#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace starlet::host {

// Fills count interleaved native s16 stereo frames, left then right. Pulls are serial.
using AudioPull = void (*)(void* context, std::int16_t* frames, std::size_t count) noexcept;

struct AudioStats {
    unsigned sample_rate = 0;
    bool device = false;            // false: a silent clock consumes the frames
    unsigned device_frames = 0;     // the device buffer SDL granted
    unsigned ring_frames = 0;
    unsigned peak = 0;              // largest sample magnitude taken from the port
    std::uint64_t frames = 0;       // frames taken from the port: pulled, or written and kept
    std::uint64_t nonzero_samples = 0;
    // Device requests the ring could not fill, and the silent frames they got.
    std::uint64_t underruns = 0, underrun_frames = 0;
    // Writes refused because the ring was full.
    std::uint64_t dropped_writes = 0, dropped_frames = 0;
    // Device requests more than 1 7/8 buffers after the previous one, and the time beyond that.
    std::uint64_t late_requests = 0, late_request_us = 0;
};

// SDL2 audio on the default device. Without a device, a silent clock consumes the frames at the
// same rate. See docs/Host-services.md.
//
// Call open_*, close and the destructor from one thread at a time. They use host memory: a port with
// its own operator new calls them in its host-allocation scope.
class AudioOutput {
public:
    AudioOutput();
    ~AudioOutput();
    AudioOutput(const AudioOutput&) = delete;
    AudioOutput& operator=(const AudioOutput&) = delete;

    // A Starlet thread calls pull for 5 ms at a time.
    void open_pull(unsigned sample_rate, AudioPull pull, void* context);
    // buffer_ms is raised to the least the device needs. A write that does not fit is dropped whole.
    void open_push(unsigned sample_rate, unsigned buffer_ms = 120);
    // Push mode, one producer thread. False when the frames were dropped.
    bool write(const std::int16_t* frames, std::size_t count) noexcept;
    // No pull and no device request runs once it returns.
    void close() noexcept;

    // Frames written and not yet taken by the device.
    std::size_t queued() const noexcept;

    bool is_open() const noexcept;
    unsigned sample_rate() const noexcept;
    // Empty while a device is open.
    std::string device_error() const;
    AudioStats stats() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
