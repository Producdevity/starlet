#include "audio_clock.hpp"

#include <thread>

namespace starlet::host {

AudioClock::time_point AudioClock::now() noexcept {
    return time_point(std::chrono::steady_clock::now().time_since_epoch());
}

void AudioClock::sleep_until(time_point when) noexcept {
    std::this_thread::sleep_until(std::chrono::steady_clock::time_point(when.time_since_epoch()));
}

}
