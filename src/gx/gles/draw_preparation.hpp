#pragma once

#include "starlet/gx/draw.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <mutex>
#include <thread>
#include <vector>

namespace starlet::gx::gl {

// Plans the draws of a large batch on the calling thread and up to two workers.
class DrawPreparation {
public:
    DrawPreparation();
    ~DrawPreparation() { stop(); }
    // Throws the first draw's error.
    std::vector<GlesDrawPipeline> plan(const DrawPacket* packets, std::size_t count, FramebufferFetch fetch);

private:
    struct Job {
        const DrawPacket* packets;
        FramebufferFetch fetch;
        std::vector<GlesDrawPipeline>& plans;
        std::vector<std::exception_ptr>& errors;
        std::atomic<std::size_t> next{0};
    };
    static void run(Job& job) noexcept;
    void stop() noexcept;
    std::mutex mutex_;
    std::condition_variable changed_, completed_;
    std::vector<std::thread> workers_;
    Job* job_ = nullptr;
    std::uint64_t generation_ = 0;
    unsigned remaining_ = 0;
    bool stopping_ = false;
};
}
