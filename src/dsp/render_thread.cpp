#include "render_thread.hpp"

#include "starlet/os/thread_name.hpp"

#include <chrono>
#include <ctime>
#if defined(__linux__)
#include <pthread.h>
#include <sched.h>
#endif

namespace starlet::dsp {
namespace {

using Clock = std::chrono::steady_clock;

constexpr auto kSpin = std::chrono::microseconds(200);
// About what a futex wake and wait cost the two threads on a Cortex-A53.
constexpr auto kRenderPoll = std::chrono::microseconds(30);

template <class Ready> bool spin(Ready ready, std::chrono::microseconds budget) {
    const auto until = Clock::now() + budget;
    for (unsigned n = 0;; ++n) {
        if (ready()) return true;
        if ((n & 63) == 63 && Clock::now() >= until) return false;
#if defined(__aarch64__)
        asm volatile("yield");
#endif
    }
}

} // namespace

std::uint64_t thread_cpu_ns() {
    timespec t{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return std::uint64_t(t.tv_sec) * 1000000000ull + std::uint64_t(t.tv_nsec);
}

RenderThread::~RenderThread() {
    if (!worker_.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    wake_.notify_one();
    worker_.join();
}

void RenderThread::submit(bool wake_worker) {
    if (!worker_.joinable()) worker_ = std::thread([this] { work(); });
    submitted_.fetch_add(1);
    unwoken_ = !wake_worker;
    if (wake_worker) wake();
}

void RenderThread::wake() {
    if (!worker_blocked_.load()) return;
    // Once the lock has been free, a blocked worker waits on wake_. Notifying outside the lock spares it
    // a second block on the mutex.
    { std::lock_guard<std::mutex> lock(mutex_); }
    wake_.notify_one();
}

void RenderThread::wait(std::uint32_t count) {
    // The counters wrap.
    const auto done = [&] { return static_cast<std::int32_t>(completed_.load() - count) >= 0; };
    if (done()) return;
    if (unwoken_) wake();
    unwoken_ = false;
    if (spin(done, kSpin)) return;
    std::unique_lock<std::mutex> lock(mutex_);
    caller_blocked_.store(true);
    done_.wait(lock, done);
    caller_blocked_.store(false);
}

void RenderThread::work() {
    os::name_thread("dsp-render");
#if defined(__linux__)
    if (batch_) {
        sched_param param{};
        pthread_setschedparam(pthread_self(), SCHED_BATCH, &param);
    }
#endif
    const auto ready = [this] { return completed_.load() != submitted_.load(); };
    // Polls for the next job only inside a frame, and only while the previous wait there was shorter than
    // kRenderPoll: a longer poll costs more than a wake.
    bool frame_end = true, quick = true;
    for (;;) {
        const auto since = Clock::now();
        if (!(!frame_end && quick && spin(ready, kRenderPoll)) && !ready()) {
            std::unique_lock<std::mutex> lock(mutex_);
            worker_blocked_.store(true);
            wake_.wait(lock, [&] { return ready() || stop_; });
            worker_blocked_.store(false);
            if (!ready()) return;
        }
        if (!frame_end) quick = Clock::now() - since < kRenderPoll;
        frame_end = run_();
        completed_.fetch_add(1);
        if (caller_blocked_.load()) {
            { std::lock_guard<std::mutex> lock(mutex_); }
            done_.notify_all();
        }
    }
}

} // namespace starlet::dsp
