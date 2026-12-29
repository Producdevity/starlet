#pragma once

#include "starlet/gx/state.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace starlet::gx::gl {

inline constexpr unsigned xf_clip_disable = 0x1005, xf_viewport = 0x101a, xf_projection = 0x1020;
using Box = std::array<float, 6>; // Min xyz, max xyz.

inline float xf_float(const State& state, unsigned address) {
    const auto word = state.xf(static_cast<std::uint16_t>(address));
    float value;
    std::memcpy(&value, &word, 4);
    return value;
}
struct Projection {
    Box p;
    bool ortho;
    explicit Projection(const State& state) : ortho(state.xf(xf_projection + 6) != 0) {
        for (unsigned i = 0; i < 6; ++i) p[i] = xf_float(state, xf_projection + i);
    }
};
inline Box bounds(const std::uint8_t* records, std::size_t count, std::size_t stride) {
    Box box{{INFINITY, INFINITY, INFINITY, -INFINITY, -INFINITY, -INFINITY}};
    for (std::size_t v = 0; v < count; ++v) {
        float position[3];
        std::memcpy(position, records + v * stride, sizeof position);
        for (unsigned k = 0; k < 3; ++k) {
            box[k] = std::min(box[k], position[k]);
            box[3 + k] = std::max(box[3 + k], position[k]);
        }
    }
    return box;
}
}
