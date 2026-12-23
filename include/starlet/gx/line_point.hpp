#pragma once

#include "starlet/gx/vertex_stream.hpp"

namespace starlet::gx {

struct LinePointSetup {
    std::array<float, 6> projection{}; // XF 0x1020..0x1025.
    bool orthographic = false;
    float viewport_x = 0, viewport_y = 0; // XF 0x101a and 0x101b: half the size in pixels; GX's y is negative.
    float size = 0; // Line width or point size in pixels.
    // Per input coordinate: the change that offsets its generated S (elements 0 and 1) and T (2 and 3).
    std::array<std::array<float, 4>, 8> offsets{};
};
// The offset for a BP 0x22 texture offset code, in normalized texture coordinates.
float line_point_texture_offset(unsigned code);
struct LinePointResult {
    std::uint32_t vertices = 0, indices = 0;
};
// Appends screen-aligned quads, as GX draws lines and points. records hold eye-space positions; primitive
// is 0xA8 lines, 0xB0 line strip or 0xB8 points. Drops primitives that reach the eye plane.
LinePointResult expand_lines_points(std::uint8_t primitive, const std::uint8_t* records, std::uint32_t count,
                                    const StreamFormat& format, const LinePointSetup& setup,
                                    std::vector<std::uint8_t>& vertices, std::vector<std::uint32_t>& indices,
                                    std::uint32_t first_index);

} // namespace starlet::gx
