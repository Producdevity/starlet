#include "task_thread.hpp"

#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

using aurora::starlet_backend::TaskThread;

namespace {
void check(bool value, const char* what) {
    if (!value) throw std::runtime_error(what);
}

std::string failure;
void failed(const char* message) { failure = message; }

void destruction_finishes_the_tasks() {
    // As when the game exits with a drain under way: the buffer the task reads is freed right after.
    auto buffer = std::make_unique<int>(3);
    int read = 0;
    {
        TaskThread thread(failed);
        check(thread.start([] { return true; }, [] {}), "started");
        thread.post([] { std::this_thread::sleep_for(std::chrono::milliseconds(50)); });
        thread.post([&] { read = *buffer; });
    }
    buffer.reset();
    check(read == 3, "both tasks ran");
}

void waiting_covers_the_running_task() {
    TaskThread thread(failed);
    check(thread.start([] { return true; }, [] {}), "started");
    int done = 0;
    for (int i = 1; i <= 200; ++i) {
        thread.post([&] { ++done; });
        thread.post([&] { ++done; });
        thread.wait_idle();
        check(done == 2 * i, "no task is left");
    }
}

void a_failed_task_does_not_stop_the_next() {
    TaskThread thread(failed);
    check(thread.start([] { return true; }, [] {}), "started");
    bool ran = false;
    thread.post([] { throw std::runtime_error("broken"); });
    thread.run([&] { ran = true; });
    check(ran && failure == "broken", "the error is reported and the next task runs");
    TaskThread refused(failed);
    check(!refused.start([] { return false; }, [] {}), "a thread that cannot begin does not start");
}
} // namespace

int main() {
    try {
        destruction_finishes_the_tasks();
        waiting_covers_the_running_task();
        a_failed_task_does_not_stop_the_next();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
