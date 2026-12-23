// Waits between the thread that delivers mails and a model's render thread.
#pragma once

#include <chrono>

namespace starlet::dsp {

constexpr auto kSpin = std::chrono::microseconds(200);
// About what a futex wake and wait cost the two threads on a Cortex-A53.
constexpr auto kRenderPoll = std::chrono::microseconds(30);

template <class Ready> bool spin(Ready ready, std::chrono::microseconds budget = kSpin) {
    const auto until = std::chrono::steady_clock::now() + budget;
    for (unsigned n = 0;; ++n) {
        if (ready()) return true;
        if ((n & 63) == 63 && std::chrono::steady_clock::now() >= until) return false;
#if defined(__aarch64__)
        asm volatile("yield");
#endif
    }
}

// Whether the render thread polls for its next job before it blocks: only inside a frame, and only
// while the previous wait was shorter than kRenderPoll. Longer waits cost more than a wake.
class RenderWait {
public:
    // Before waiting. frame_end: the job just run was the frame's last.
    bool poll(bool frame_end) {
        frame_end_ = frame_end;
        since_ = std::chrono::steady_clock::now();
        return !frame_end && quick_;
    }
    // Once the next job is there.
    void arrived() {
        if (!frame_end_) quick_ = std::chrono::steady_clock::now() - since_ < kRenderPoll;
    }

private:
    std::chrono::steady_clock::time_point since_{};
    bool frame_end_ = true, quick_ = true;
};

} // namespace starlet::dsp
