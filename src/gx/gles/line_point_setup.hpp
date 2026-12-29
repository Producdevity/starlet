#pragma once

#include "starlet/gx/direct.hpp"
#include "starlet/gx/line_point.hpp"
#include "starlet/gx/state.hpp"

namespace starlet::gx::gl {

inline bool line_point(const Draw& draw) {
    return draw.primitive == 0xa8 || draw.primitive == 0xb0 || draw.primitive == 0xb8;
}
// The texture offset applies to the input coordinate, through the inverse of an affine texgen.
LinePointSetup line_point_setup(const State& state, const DirectProgram& plan, std::uint8_t primitive);
}
