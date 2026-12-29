#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <utility>
#include <vector>

namespace starlet::gx::gl {

// The memory that resident copies hold. One thread publishes it, any thread asks.
class ResidentRanges {
public:
    using Range = std::pair<std::uintptr_t, std::uintptr_t>;
    void publish(std::vector<Range> ranges);
    bool overlap(std::uintptr_t begin, std::size_t size) const;

private:
    // Up to inline_count ranges are also in atomics under a sequence count (odd while written), so transfers check them
    // without a lock.
    static constexpr std::size_t inline_count = 32;
    mutable std::mutex mutex_;
    std::vector<Range> ranges_;
    std::atomic<std::uint64_t> sequence_{0};
    std::atomic<std::size_t> count_{0};
    std::array<std::atomic<std::uintptr_t>, 2 * inline_count> inline_{};
};
}
