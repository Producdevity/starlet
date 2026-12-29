#include "write_back_copier.hpp"
#include "starlet/gx/sync_stats.hpp"

#if defined(__linux__)
#include <pthread.h>
#endif
#include <chrono>
#include <cstring>
#include <stdexcept>

namespace starlet::gx::gl {

void WriteBackCopier::start() {
    if (thread_.joinable()) return;
    thread_ = std::thread([this] {
#if defined(__linux__)
        pthread_setname_np(pthread_self(), "gx-copy-out");
#endif
        for (;;) {
            std::shared_ptr<Readback> r;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
                if (stopping_) return;
                r = queue_.front();
            }
            copy_out(*r);
            {
                std::lock_guard<std::mutex> lock(mutex_);
                queue_.pop_front();
                copied_.store(r->last(), std::memory_order_release);
            }
            done_.notify_all();
        }
    });
}

void WriteBackCopier::stop() {
    if (!thread_.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    thread_.join();
}

void WriteBackCopier::push(std::shared_ptr<Readback> r) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.push_back(std::move(r));
    }
    wake_.notify_one();
}

void WriteBackCopier::copy_out(Readback& r) {
    const auto start = std::chrono::steady_clock::now();
    const std::size_t stride = std::size_t(r.width) * 4;
    for (const auto& w : r.write_backs) {
        const std::size_t row_bytes = std::size_t(w->width) * 4;
        w->texels.resize(row_bytes * std::size_t(w->height));
        const std::uint8_t* from = r.mapped + std::size_t(w->row) * stride;
        if (row_bytes == stride) std::memcpy(w->texels.data(), from, w->texels.size());
        else
            for (int y = 0; y < w->height; ++y)
                std::memcpy(w->texels.data() + std::size_t(y) * row_bytes, from + std::size_t(y) * stride, row_bytes);
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        released_.emplace_back(r.pack, GLsizeiptr(stride) * r.height);
    }
    r.mapped = nullptr;
    copy_us_.fetch_add(
        std::uint64_t(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count()),
        std::memory_order_relaxed);
}

void WriteBackCopier::wait(std::uint64_t sequence) {
    std::unique_lock<std::mutex> lock(mutex_);
    sync_stats::Wait blocked(sync_stats::context("write-back-copy-wait"));
    if (!done_.wait_for(lock, std::chrono::seconds(2),
                        [&] { return copied_.load(std::memory_order_acquire) >= sequence; }))
        throw std::runtime_error("texture-copy write-back was not copied out within two seconds");
}

std::vector<PixelPack> WriteBackCopier::take_released() {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::exchange(released_, {});
}

void WriteBackCopier::destroy() {
    for (const auto& r : queue_) glDeleteBuffers(1, &r->pack);
    for (const auto& b : released_) glDeleteBuffers(1, &b.first);
}
}
