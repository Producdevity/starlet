#include "resident_ranges.hpp"

namespace starlet::gx::gl {

void ResidentRanges::publish(std::vector<Range> ranges) {
    std::lock_guard<std::mutex> lock(mutex_);
    ranges_.swap(ranges);
    const auto sequence = sequence_.load(std::memory_order_relaxed);
    sequence_.store(sequence + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    count_.store(ranges_.size(), std::memory_order_relaxed);
    for (std::size_t i = 0; i < ranges_.size() && i < inline_count; ++i) {
        inline_[2 * i].store(ranges_[i].first, std::memory_order_relaxed);
        inline_[2 * i + 1].store(ranges_[i].second, std::memory_order_relaxed);
    }
    sequence_.store(sequence + 2, std::memory_order_release);
}

bool ResidentRanges::overlap(std::uintptr_t begin, std::size_t size) const {
    const auto end = begin + size;
    for (int attempt = 0; attempt < 4; ++attempt) {
        const auto sequence = sequence_.load(std::memory_order_acquire);
        if (sequence & 1) continue;
        const auto count = count_.load(std::memory_order_relaxed);
        if (count > inline_count) break;
        bool found = false;
        for (std::size_t i = 0; i < count && !found; ++i)
            found = begin < inline_[2 * i + 1].load(std::memory_order_relaxed) &&
                    inline_[2 * i].load(std::memory_order_relaxed) < end;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (sequence_.load(std::memory_order_relaxed) == sequence) return found;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& r : ranges_)
        if (begin < r.second && r.first < end) return true;
    return false;
}
}
