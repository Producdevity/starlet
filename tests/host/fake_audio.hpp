#pragma once

// AudioOutput's clock and SDL device, stepped by the test, so the machine's load changes no result.
// Defines AudioClock and the SDL audio functions: include it in one file of an executable.

#include "audio_clock.hpp"

#include <SDL.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

namespace fake {

using Clock = starlet::host::AudioClock;

struct Sleeper {
    Clock::time_point when;
    bool woken = false;
};

inline std::mutex mutex;
inline std::condition_variable slept, woke;
inline std::vector<Sleeper*> sleepers;
inline std::atomic<Clock::rep> now{1000000000};
inline bool released = false;

struct Device {
    bool missing = false, running = false;
    SDL_AudioSpec spec{};
    Clock::time_point started;
    std::uint64_t requests = 0;
    Clock::time_point next() const {
        return started + std::chrono::nanoseconds(requests * spec.samples * 1000000000u / unsigned(spec.freq));
    }
};
inline Device device;

// Runs the device and the given number of Starlet threads, one wake at a time.
inline void advance(std::chrono::nanoseconds time, std::size_t threads) {
    std::unique_lock<std::mutex> lock(mutex);
    const auto until = Clock::time_point(Clock::duration(now)) + time;
    for (;;) {
        if (!slept.wait_for(lock, std::chrono::seconds(30), [&] { return sleepers.size() == threads; })) {
            std::fprintf(stderr, "audio: %zu threads wait for the clock, not %zu\n", sleepers.size(), threads);
            std::_Exit(1);
        }
        const auto first = std::min_element(sleepers.begin(), sleepers.end(), [](auto* a, auto* b) { return a->when < b->when; });
        const auto wake = first == sleepers.end() ? Clock::time_point::max() : (*first)->when;
        if (device.running && device.next() <= std::min(wake, until)) {
            now = device.next().time_since_epoch().count();
            ++device.requests;
            std::vector<std::int16_t> out(std::size_t(device.spec.samples) * 2, 0x5555);
            lock.unlock();
            device.spec.callback(device.spec.userdata, reinterpret_cast<Uint8*>(out.data()), int(out.size() * 2));
            lock.lock();
        } else if (wake <= until) {
            now = wake.time_since_epoch().count();
            (*first)->woken = true;
            sleepers.erase(first);
            woke.notify_all();
        } else {
            now = until.time_since_epoch().count();
            return;
        }
    }
}

// Lets the Starlet threads run on, so that close() can join them.
template <typename Close> void release(Close close) {
    {
        std::lock_guard<std::mutex> lock(mutex);
        released = true;
        woke.notify_all();
    }
    close();
    released = false;
}

}

namespace starlet::host {

AudioClock::time_point AudioClock::now() noexcept { return time_point(duration(fake::now)); }

void AudioClock::sleep_until(time_point when) noexcept {
    std::unique_lock<std::mutex> lock(fake::mutex);
    if (when <= now()) return;
    if (!fake::released) {
        fake::Sleeper self{when};
        fake::sleepers.push_back(&self);
        fake::slept.notify_all();
        fake::woke.wait(lock, [&] { return self.woken || fake::released; });
        if (self.woken) return;
        fake::sleepers.erase(std::find(fake::sleepers.begin(), fake::sleepers.end(), &self));
    }
    fake::now = std::max(fake::now.load(), when.time_since_epoch().count());
    lock.unlock();
    std::this_thread::sleep_for(std::chrono::microseconds(100));
}

}

extern "C" {
int SDLCALL SDL_InitSubSystem(Uint32) { return 0; }
void SDLCALL SDL_QuitSubSystem(Uint32) {}
int SDLCALL SDL_SetThreadPriority(SDL_ThreadPriority) { return 0; }
const char* SDLCALL SDL_GetError() { return "no fake device"; }
const char* SDLCALL SDL_GetCurrentAudioDriver() { return "fake"; }
SDL_AudioDeviceID SDLCALL SDL_OpenAudioDevice(const char*, int, const SDL_AudioSpec* desired, SDL_AudioSpec* obtained, int) {
    if (fake::device.missing) return 0;
    *obtained = *desired;
    obtained->size = Uint32(desired->samples) * 4;
    fake::device.spec = *obtained;
    return 1;
}
void SDLCALL SDL_PauseAudioDevice(SDL_AudioDeviceID, int pause) {
    std::lock_guard<std::mutex> lock(fake::mutex);
    fake::device.started = starlet::host::AudioClock::now();
    fake::device.requests = 0;
    fake::device.running = !pause;
}
void SDLCALL SDL_CloseAudioDevice(SDL_AudioDeviceID) {
    std::lock_guard<std::mutex> lock(fake::mutex);
    fake::device.running = false;
}
}
