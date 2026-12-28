// AudioOutput with the real SDL and the real clock. Checks no pacing: that depends on the machine's load.
#include "starlet/host/audio_output.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

using namespace starlet::host;

#ifdef STARLET_HOST_LOAD_SDL2
// SDL3 exports these names with other signatures.
extern "C" {
void SDL_InitSubSystem() { std::abort(); }
void SDL_OpenAudioDevice() { std::abort(); }
void SDL_PauseAudioDevice() { std::abort(); }
void SDL_CloseAudioDevice() { std::abort(); }
}
#endif

namespace {

void require(bool value, const char* why) {
    if (!value) {
        std::fprintf(stderr, "audio device: %s\n", why);
        std::exit(1);
    }
}

void count_frames(void* context, std::int16_t* frames, std::size_t count) noexcept {
    for (std::size_t i = 0; i < count * 2; ++i) frames[i] = 1000;
    *static_cast<std::atomic<std::uint64_t>*>(context) += count;
}

void plays(bool with_device) {
    std::atomic<std::uint64_t> pulled{0};
    AudioOutput output;
    output.open_pull(32000, count_frames, &pulled);
    const AudioStats opened = output.stats();
    require(opened.device == with_device && output.device_error().empty() == with_device,
            with_device ? "the dummy driver opens" : "no device, and why");
    require(!with_device || opened.device_frames > 0, "the device buffer SDL granted");
    // More than the ring holds, so something consumes it.
    for (int i = 0; i < 3000 && pulled <= 2 * opened.ring_frames; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    require(pulled > 2 * opened.ring_frames, "the output consumes the pulled frames");
    output.close();
    require(!output.is_open() && output.stats().frames == pulled, "pulled frames are counted");
}

}

int main() {
    setenv("SDL_AUDIODRIVER", "dummy", 1);
    plays(true);
    // Stands in for a handheld without an audio device.
    setenv("SDL_AUDIODRIVER", "starlet-missing", 1);
    plays(false);
    std::puts("audio device: the dummy driver and no device");
    return 0;
}
