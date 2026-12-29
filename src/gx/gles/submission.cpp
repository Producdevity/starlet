#include "submission.hpp"
#include "starlet/gx/gles/program_cache.hpp"
#include "starlet/gx/sync_stats.hpp"

#include <cstdio>
#include <future>
#include <stdexcept>
#include <utility>
#ifdef __linux__
#include <sys/resource.h>
#endif

namespace starlet::gx::gl {
namespace {
constexpr double stall_ms = 100; // A visible freeze.
constexpr unsigned max_stalls = 40;
}

struct Submission::StallLog {
    struct Usage {
        double cpu_ms = 0;
        long faults = 0;
    };
    static Usage usage() {
#ifdef __linux__
        rusage u{};
        getrusage(RUSAGE_THREAD, &u);
        return {(u.ru_utime.tv_sec + u.ru_stime.tv_sec) * 1e3 + (u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1e3,
                u.ru_majflt};
#else
        return {};
#endif
    }
    explicit StallLog(Submission& s) : submission(s) {}
    ~StallLog() {
        const auto now = std::chrono::steady_clock::now();
        const double wall = std::chrono::duration<double, std::milli>(now - start).count();
        if (wall < stall_ms || ++submission.stalls_ > max_stalls) return;
        const auto end = usage();
        const auto& work = program_work();
        std::fprintf(
            stderr,
            "GL thread: %.0f ms in one task at %.1f s: CPU %.0f ms, %ld major faults; %u shaders compiled, %u loaded "
            "(files %.0f ms, driver %.0f ms)\n",
            wall, std::chrono::duration<double>(now - submission.created_).count(), end.cpu_ms - before.cpu_ms,
            end.faults - before.faults, work.compiled - programs.compiled, work.loaded - programs.loaded,
            work.read_ms - programs.read_ms, work.driver_ms - programs.driver_ms);
    }
    Submission& submission;
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    const Usage before = usage();
    const ProgramWork programs = program_work();
};

void Submission::start(std::function<void()> bind, std::function<void()> unbind) {
    stopping_ = false;
    failure_ = nullptr;
    unbind_ = std::move(unbind);
    std::promise<std::thread::id> started;
    auto id = started.get_future();
    thread_ = std::thread([this, bind = std::move(bind), &started] {
        bind();
        started.set_value(std::this_thread::get_id());
        loop();
    });
    id_ = id.get();
    running_ = true;
}

void Submission::start_on(std::function<void(std::function<void()>)> post) {
    stopping_ = false;
    failure_ = nullptr;
    unbind_ = nullptr;
    post_ = std::move(post);
    id_ = std::this_thread::get_id();
    running_ = true;
}

void Submission::stop() {
    if (post_) {
        std::unique_lock<std::mutex> lock(mutex_);
        done_.wait(lock, [&] { return completed_ >= submitted_; });
        post_ = nullptr;
        running_ = false;
        id_ = {};
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    ready_.notify_all();
    thread_.join();
    running_ = false;
    id_ = {};
}

void Submission::run(std::function<void()> op, bool wait) {
    if (!running_ || std::this_thread::get_id() == id_) {
        op();
        return;
    }
    std::unique_lock<std::mutex> lock(mutex_);
    if (failure_) std::rethrow_exception(failure_);
    {
        sync_stats::Wait blocked("gl-queue-full");
        done_.wait(lock, [&] { return (post_ ? submitted_ - completed_ : queue_.size()) < limit_ || failure_; });
    }
    if (failure_) std::rethrow_exception(failure_);
    if (sync_stats::enabled()) {
        const char* tag = sync_stats::context("gl: other");
        op = [tag, inner = std::move(op)] {
            sync_stats::Task timed(tag);
            inner();
        };
    }
    const auto target = ++submitted_;
    if (post_) {
        lock.unlock();
        post_([this, op = std::move(op)]() mutable { run_task(op); });
        if (!wait) return;
        lock.lock();
    } else {
        queue_.push_back(std::move(op));
        ready_.notify_one();
        if (!wait) return;
    }
    sync_stats::Wait blocked(sync_stats::context("gl-sync-other"));
    done_.wait(lock, [&] { return completed_ >= target || failure_; });
    if (failure_) std::rethrow_exception(failure_);
}

void Submission::wait_until(const std::function<bool()>& arrived, const char* timeout) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (failure_) std::rethrow_exception(failure_);
    poll_now_ = true;
    ready_.notify_one();
    bool done;
    {
        sync_stats::Wait blocked(sync_stats::context("gl-sync-other"));
        done = done_.wait_for(lock, std::chrono::seconds(2), [&] { return arrived() || failure_; });
    }
    if (failure_) std::rethrow_exception(failure_);
    if (!done) throw std::runtime_error(timeout);
}

void Submission::loop() {
    for (;;) {
        std::function<void()> op;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (pending_()) {
                // Publishes a readback soon after its fence signals.
                {
                    sync_stats::Wait idle("gl-idle-readback-pending");
                    ready_.wait_for(lock, std::chrono::milliseconds(1),
                                    [&] { return stopping_ || !queue_.empty() || poll_now_; });
                }
                if (queue_.empty() && !stopping_) {
                    poll_now_ = false;
                    lock.unlock();
                    poll_readbacks();
                    continue;
                }
            } else {
                sync_stats::Wait idle("gl-idle-no-work");
                ready_.wait(lock, [&] { return stopping_ || !queue_.empty(); });
            }
            if (queue_.empty()) break;
            op = std::move(queue_.front());
            queue_.pop_front();
        }
        run_task(op);
    }
    if (unbind_) unbind_();
}

void Submission::run_task(std::function<void()>& op) {
    StallLog stall(*this);
    try {
        op();
        if (pending_()) collect_(false);
    } catch (...) {
        latch_failure();
    }
    op = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ++completed_;
    }
    done_.notify_all();
}

void Submission::poll_readbacks() {
    try {
        collect_(true);
    } catch (...) {
        latch_failure();
    }
    // Readers check for arrival under the mutex, which orders the publication before their wait.
    {
        std::lock_guard<std::mutex> lock(mutex_);
    }
    done_.notify_all();
}

void Submission::latch_failure() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!failure_) {
        failure_ = std::current_exception();
        try {
            throw;
        } catch (const std::exception& e) {
            std::fprintf(stderr, "GLES renderer failed: %s\n", e.what());
        } catch (...) {
        }
    }
    failed_ = true;
}
}
