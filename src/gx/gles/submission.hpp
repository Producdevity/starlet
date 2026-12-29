#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>

namespace starlet::gx::gl {

// Runs GL work in call order, or inline when not started. Between tasks it collects finished readbacks.
class Submission {
public:
    // failed: set with the first exception of a task. pending: whether readbacks wait for their fences.
    // collect(idle): publishes finished ones; an idle GL thread flushes, because the driver may hold queued commands.
    Submission(std::atomic<bool>& failed, std::size_t limit, std::function<bool()> pending,
               std::function<void(bool idle)> collect)
        : failed_(failed), limit_(limit), pending_(std::move(pending)), collect_(std::move(collect)) {}
    // A thread of its own, on which bind makes the context current.
    void start(std::function<void()> bind, std::function<void()> unbind);
    // The calling thread, which the host owns; post hands it tasks.
    void start_on(std::function<void(std::function<void()>)> post);
    // Finishes the queued tasks.
    void stop();
    bool running() const { return running_; }
    bool on_host_thread() const { return post_ && std::this_thread::get_id() == id_; }

    // Rethrows an earlier task's exception.
    void run(std::function<void()> op, bool wait);
    // Whether the calling thread can wait for a readback without a task.
    bool collects_between_tasks() const { return running_ && !post_ && std::this_thread::get_id() != id_; }
    void wait_until(const std::function<bool()>& arrived, const char* timeout);

private:
    struct StallLog;
    void loop();
    void run_task(std::function<void()>& op);
    void poll_readbacks();
    // In a catch block, for the owner to see next.
    void latch_failure();
    std::atomic<bool>& failed_;
    const std::size_t limit_;
    const std::function<bool()> pending_;
    const std::function<void(bool idle)> collect_;
    std::thread thread_;
    std::thread::id id_;
    std::mutex mutex_;
    std::condition_variable ready_, done_;
    std::deque<std::function<void()>> queue_;
    std::uint64_t submitted_ = 0, completed_ = 0;
    bool running_ = false, stopping_ = false;
    // Set by a thread that waits for a readback.
    bool poll_now_ = false;
    std::exception_ptr failure_;
    std::function<void()> unbind_;
    std::function<void(std::function<void()>)> post_;
    const std::chrono::steady_clock::time_point created_ = std::chrono::steady_clock::now();
    unsigned stalls_ = 0;
};
}
