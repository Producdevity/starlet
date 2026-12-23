// The thread a microcode model renders on, and its hand-over with the thread that delivers mails.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

namespace starlet::dsp {

// CPU time of the calling thread.
std::uint64_t thread_cpu_ns();

// Runs jobs in order. The caller keeps their data and synchronises it by these counts: job n (from 0) is
// published by submit() and done once wait(n + 1) returns. Both threads spin briefly before they block, and
// wake each other only when blocked, as a futex wake costs about 40 us on a Cortex-A53.
class RenderThread {
public:
    // run does the oldest job and returns whether it was its frame's last. batch: SCHED_BATCH, so that
    // a wake on the guest CPU's core does not preempt the guest.
    explicit RenderThread(std::function<bool()> run, bool batch = false) : run_(std::move(run)), batch_(batch) {}
    // Runs the jobs still submitted.
    ~RenderThread();
    RenderThread(const RenderThread&) = delete;
    RenderThread& operator=(const RenderThread&) = delete;

    // Without wake, a blocked thread starts the job only after a later submit or wait.
    void submit(bool wake = true);
    std::uint32_t submitted() const { return submitted_.load(std::memory_order_relaxed); }
    // Mail thread: until count jobs are done.
    void wait(std::uint32_t count);
    void drain() { wait(submitted()); }

private:
    void work();
    void wake();

    const std::function<bool()> run_;
    const bool batch_;
    // Sequentially consistent: a thread sets its blocked flag, then checks the other's counter under the
    // mutex, so no wake is lost between a spin and a block.
    std::atomic<std::uint32_t> submitted_{0}, completed_{0};
    std::atomic<bool> worker_blocked_{false}, caller_blocked_{false};
    std::mutex mutex_;
    std::condition_variable wake_, done_;
    bool unwoken_ = false;   // mail thread: a job was submitted without a wake
    bool stop_ = false;
    std::thread worker_;
};

} // namespace starlet::dsp
