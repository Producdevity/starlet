#pragma once

#include <chrono>

namespace starlet::host {

// The steady clock. The audio tests define their own, so this one stays out of their link.
struct AudioClock {
    using duration = std::chrono::nanoseconds;
    using rep = duration::rep;
    using period = duration::period;
    using time_point = std::chrono::time_point<AudioClock>;
    static constexpr bool is_steady = true;

    static time_point now() noexcept;
    static void sleep_until(time_point when) noexcept;
};

}
