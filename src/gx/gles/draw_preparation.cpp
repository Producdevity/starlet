#include "draw_preparation.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace starlet::gx::gl {

DrawPreparation::DrawPreparation() {
    const auto cores = std::thread::hardware_concurrency();
    const auto count = cores > 1 ? std::min(2u, cores - 1) : 0;
    try {
        for (unsigned i = 0; i < count; ++i)
            workers_.emplace_back([this] {
                std::uint64_t seen = 0;
                std::unique_lock<std::mutex> lock(mutex_);
                for (;;) {
                    changed_.wait(lock, [&] { return stopping_ || generation_ != seen; });
                    if (stopping_) return;
                    seen = generation_;
                    auto* job = job_;
                    lock.unlock();
                    run(*job);
                    lock.lock();
                    if (!--remaining_) completed_.notify_one();
                }
            });
    } catch (...) {
        stop();
        throw;
    }
}

std::vector<GlesDrawPipeline> DrawPreparation::plan(const DrawPacket* packets, std::size_t count,
                                                    FramebufferFetch fetch) {
    std::vector<GlesDrawPipeline> plans(count);
    std::vector<std::exception_ptr> errors(count);
    Job job{packets, fetch, plans, errors};
    {
        std::lock_guard<std::mutex> lock(mutex_);
        job_ = &job;
        remaining_ = static_cast<unsigned>(workers_.size());
        ++generation_;
    }
    changed_.notify_all();
    run(job);
    {
        std::unique_lock<std::mutex> lock(mutex_);
        completed_.wait(lock, [&] { return remaining_ == 0; });
        job_ = nullptr;
    }
    for (const auto& error : errors)
        if (error) std::rethrow_exception(error);
    return plans;
}

void DrawPreparation::run(Job& job) noexcept {
    for (;;) {
        const auto index = job.next.fetch_add(1, std::memory_order_relaxed);
        if (index >= job.plans.size()) return;
        try {
            auto result = plan_gles_draw(job.packets[index], job.fetch, false);
            if (!result) throw std::runtime_error(result.status.message);
            job.plans[index] = std::move(result.pipeline);
        } catch (...) {
            job.errors[index] = std::current_exception();
        }
    }
}

void DrawPreparation::stop() noexcept {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    changed_.notify_all();
    for (auto& worker : workers_)
        if (worker.joinable()) worker.join();
}
}
