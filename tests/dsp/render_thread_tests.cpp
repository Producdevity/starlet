#include "render_thread.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <vector>

using starlet::dsp::RenderThread;

namespace {

int failures = 0;
void check(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
}

// Job data has no lock, so ThreadSanitizer sees a job that starts or ends out of turn.
void ring(bool wake_all) {
    constexpr std::uint32_t slots = 4, jobs = 20000;
    std::uint32_t input[slots] = {}, next = 0;
    std::vector<std::uint32_t> output;
    RenderThread thread([&] {
        output.push_back(input[next % slots]);
        ++next;
        return next % 7 == 0;
    });
    for (std::uint32_t n = 0; n < jobs; ++n) {
        thread.wait(n - slots + 1);
        input[n % slots] = n * 3;
        thread.submit(wake_all || n % 3 == 0);
        if (n % 1000 == 999) {
            thread.drain();
            check(output.size() == n + 1, "drain returns once every job is done");
        }
        if (n % 5000 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    thread.drain();
    bool ordered = output.size() == jobs;
    for (std::uint32_t n = 0; ordered && n < jobs; ++n) ordered = output[n] == n * 3;
    check(ordered, "jobs run once each, in order");
}

void unwoken() {
    int done = 0;
    RenderThread thread([&] {
        ++done;
        return true;
    });
    thread.submit();
    thread.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(5)); // the thread blocks
    thread.submit(false);
    thread.drain();
    check(done == 2, "drain wakes the thread for a job submitted without a wake");
}

void destruction() {
    int done = 0;
    {
        RenderThread thread([&] {
            ++done;
            return true;
        });
        for (int i = 0; i < 100; ++i) thread.submit(false);
    }
    check(done == 100, "the destructor runs the submitted jobs");
    RenderThread unused([] { return true; });
    unused.drain();
}

} // namespace

int main() {
    ring(true);
    ring(false);
    unwoken();
    destruction();
    return failures ? 1 : 0;
}
