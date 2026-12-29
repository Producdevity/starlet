#pragma once

#include <cstdint>

namespace starlet::gx::gl {

// The segment and the frame being recorded.
struct RecordingClock {
    std::uint64_t segment = 1, frame = 1;
};
}
