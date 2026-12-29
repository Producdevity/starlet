#include "culling.hpp"
#include "line_point_setup.hpp"

namespace starlet::gx::gl {

bool misses_scissor(const State& state, const Draw& draw, MemoryReader& memory, ArrayViews& views) {
    Box box;
    if (line_point(draw) || !position_box(state, draw, memory, views, box)) return false;
    float m[12], v[6];
    std::memcpy(m, state.xf_data() + state.matrix_index(0) * 4, sizeof m);
    for (unsigned i = 0; i < 6; ++i) v[i] = xf_float(state, xf_viewport + i);
    const Projection projection(state);
    float low[2] = {INFINITY, INFINITY}, high[2] = {-INFINITY, -INFINITY};
    for (unsigned c = 0; c < 8; ++c) {
        const auto corner = project_corner(m, projection, box, c);
        if (!std::isfinite(corner.w) || !(corner.w > 0)) return false;
        const float screen[2] = {corner.x / corner.w * v[0] + v[3], corner.y / corner.w * v[1] + v[4]};
        for (unsigned a = 0; a < 2; ++a) {
            if (!std::isfinite(screen[a])) return false;
            low[a] = std::min(low[a], screen[a]);
            high[a] = std::max(high[a], screen[a]);
        }
    }
    // In GX screen units viewport and scissor share the quad offset. A scissor it wraps past 2048 is not judged.
    const std::uint32_t words[2] = {state.bp(0x20), state.bp(0x21)}, offset = state.bp(0x59);
    for (unsigned a = 0; a < 2; ++a) {
        const int first = int((words[0] >> (a ? 0 : 12)) & 0x7ff), last = int((words[1] >> (a ? 0 : 12)) & 0x7ff);
        const int q = int((offset >> (a ? 10 : 0)) & 0x3ff) * 2;
        if (first - q + 2048 < (a ? EfbLayout::rows : EfbLayout::width)) return false;
        // Edges on a pixel's centre do not cover it.
        if (high[a] <= float(first) || low[a] >= float(last + 1)) return true;
    }
    return false;
}

bool covers_scissor(const State& state, const std::uint8_t* eyes, std::uint32_t count, std::uint32_t index_count,
                    std::size_t stride, const DirectRasterState& s) {
    const auto& r = s.raster;
    if (count != 4 || index_count != 6 || !r.strip || r.split || r.cull || !r.color_write || !s.alpha_write ||
        r.alpha_factors || (r.blend && (r.subtract || r.source_factor != 1 || r.destination_factor != 0)) ||
        (r.depth_test && r.depth_compare != 7) || r.scissor.width <= 0 || r.scissor.height <= 0 ||
        state.xf(xf_clip_disable))
        return false;
    const Projection projection(state);
    if (!projection.ortho) return false;
    const auto& p = projection.p;
    float x[4], y[4];
    for (unsigned v = 0; v < 4; ++v) {
        float eye[3];
        std::memcpy(eye, eyes + v * stride, sizeof eye);
        const float z = eye[2] * p[4] + p[5]; // GX depth: -1 to 0.
        if (!(z >= -1 && z <= 0)) return false;
        x[v] = r.viewport.x + (eye[0] * p[0] + p[1] + 1) * 0.5f * r.viewport.width;
        y[v] = r.viewport.y + (eye[1] * p[2] + p[3] + 1) * 0.5f * r.viewport.height;
    }
    if (!((x[0] == x[1] && y[1] == y[2] && x[2] == x[3] && y[3] == y[0]) ||
          (y[0] == y[1] && x[1] == x[2] && y[2] == y[3] && x[3] == x[0])))
        return false;
    // The outer pixels' centres suffice; a quarter pixel absorbs rounding.
    const auto covers = [](float a, float b, int first, int size) {
        return std::min(a, b) <= first + 0.25f && std::max(a, b) >= first + size - 0.25f;
    };
    return covers(x[0], x[2], r.scissor.x, r.scissor.width) && covers(y[0], y[2], r.scissor.y, r.scissor.height);
}
}
