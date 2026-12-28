#pragma once

#include <condition_variable>
#include <deque>
#include <exception>
#include <functional>
#include <future>
#include <mutex>
#include <thread>
#include <utility>

namespace aurora::starlet_backend {

class TaskThread {
public:
    explicit TaskThread(void (*failed)(const char* message)) : failed_(failed) {}
    ~TaskThread() { stop(); }

    // begin and end run on the thread.
    bool start(std::function<bool()> begin, std::function<void()> end) {
        std::promise<bool> ready;
        auto result = ready.get_future();
        thread_ = std::thread([this, begin = std::move(begin), end = std::move(end), &ready] {
            const bool begun = begin();
            ready.set_value(begun);
            if (begun) {
                loop();
                end();
            }
        });
        if (!result.get()) {
            thread_.join();
            return false;
        }
        return true;
    }

    void post(std::function<void()> task) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            tasks_.push_back(std::move(task));
        }
        ready_.notify_one();
    }

    void run(std::function<void()> task) {
        std::promise<void> done;
        post([&] {
            task();
            done.set_value();
        });
        done.get_future().get();
    }

    void wait_idle() {
        std::unique_lock<std::mutex> lock(mutex_);
        idle_.wait(lock, [this] { return tasks_.empty() && !running_; });
    }

    void stop() {
        if (!thread_.joinable()) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        ready_.notify_one();
        thread_.join();
    }

private:
    void loop() {
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                running_ = false;
                if (tasks_.empty()) {
                    idle_.notify_all();
                }
                ready_.wait(lock, [this] { return stopping_ || !tasks_.empty(); });
                if (tasks_.empty()) {
                    return;
                }
                task = std::move(tasks_.front());
                tasks_.pop_front();
                running_ = true;
            }
            try {
                task();
            } catch (const std::exception& e) {
                failed_(e.what());
            }
        }
    }

    void (*failed_)(const char*);
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable ready_, idle_;
    std::deque<std::function<void()>> tasks_;
    bool running_ = false, stopping_ = false;
};

} // namespace aurora::starlet_backend
