#pragma once

#include "starlet/gx/vertex.hpp"

#include <algorithm>
#include <array>
#include <cstdint>

namespace starlet::gx::gl {

// The normal, binormal and tangent that the XF latched.
class NormalLatch {
public:
    void capture(const State& state, const Draw& draw, MemoryReader& memory) {
        LatchedNormal captured;
        if (const auto count = capture_normal(state, draw, memory, captured)) {
            // A narrower capture keeps an earlier one's remaining components.
            if (is_pending_ && count < pending_.count) resolve();
            pending_ = captured;
            is_pending_ = true;
            components_ = std::max<std::uint8_t>(components_, static_cast<std::uint8_t>(count));
        }
    }
    // Decodes what was captured, which only draws that read the latch need.
    void resolve() {
        if (!is_pending_) return;
        is_pending_ = false;
        auto vectors = vectors_;
        decode_normal(pending_, vectors);
        if (vectors != vectors_) {
            vectors_ = vectors;
            ++revision_;
        }
    }
    // 0, 3 or 9.
    std::uint8_t components() const { return components_; }
    const std::array<float, 9>& vectors() const { return vectors_; }
    std::uint64_t revision() const { return revision_; }

private:
    std::uint8_t components_ = 0;
    std::array<float, 9> vectors_{};
    std::uint64_t revision_ = 0;
    LatchedNormal pending_;
    bool is_pending_ = false;
};
}
