// Waits between the thread that delivers mails and a model's render thread.
#pragma once

#include <chrono>

namespace starlet::dsp {

constexpr auto kSpin = std::chrono::microseconds(200);

// Polls ready() for up to kSpin; true once it holds.
template <class Ready> bool spin(Ready ready) {
    const auto until = std::chrono::steady_clock::now() + kSpin;
    for (unsigned n = 0;; ++n) {
        if (ready()) return true;
        if ((n & 63) == 63 && std::chrono::steady_clock::now() >= until) return false;
#if defined(__aarch64__)
        asm volatile("yield");
#endif
    }
}

// Whether the render thread polls for its next job before it blocks. Polling only pays when
// the job comes within kSpin: the CPU answers a block in a few hundred microseconds or less
// depending on the game, and the next frame is a video frame away. So the thread polls only
// inside a frame, and only while the previous wait there was shorter than the poll.
class RenderWait {
public:
    // Before waiting; frame_end: the job just run was the frame's last.
    bool poll(bool frame_end) {
        frame_end_ = frame_end;
        since_ = std::chrono::steady_clock::now();
        return !frame_end && quick_;
    }
    // Once the next job is there.
    void arrived() {
        if (!frame_end_) quick_ = std::chrono::steady_clock::now() - since_ < kSpin;
    }

private:
    std::chrono::steady_clock::time_point since_{};
    bool frame_end_ = true, quick_ = true;
};

} // namespace starlet::dsp
