#pragma once

#include "array_views.hpp"
#include "float_array.hpp"
#include "projection.hpp"
#include "starlet/gx/direct.hpp"
#include "starlet/gx/vertex.hpp"

namespace starlet::gx::gl {

// Byte-identical vertices make every triangle's area zero.
inline bool zero_area(const Draw& draw) {
    const auto n = draw.vertex_count;
    const bool valid = (draw.primitive == 0x80 && (n % 4 == 0 || n % 4 == 3)) ||
                       (draw.primitive == 0x90 && n % 3 == 0) ||
                       ((draw.primitive == 0x98 || draw.primitive == 0xa0) && n >= 3);
    if (!valid || n < 3 || !draw.layout.stride || draw.vertices.size != draw.layout.stride * n) return false;
    for (std::size_t i = 1; i < n; ++i)
        if (std::memcmp(draw.vertices.data, draw.vertices.data + i * draw.layout.stride, draw.layout.stride))
            return false;
    return true;
}

struct Projected {
    float x, y, eye_z, w;
};
// m: 3x4 rows.
inline Projected project_corner(const float* m, const Projection& to, const Box& box, unsigned corner) {
    const float x = box[corner & 1 ? 3 : 0], y = box[corner & 2 ? 4 : 1], z = box[corner & 4 ? 5 : 2];
    const float ex = m[0] * x + m[1] * y + m[2] * z + m[3];
    const float ey = m[4] * x + m[5] * y + m[6] * z + m[7];
    const float ez = m[8] * x + m[9] * y + m[10] * z + m[11];
    return {ex * to.p[0] + (to.ortho ? to.p[1] : ez * to.p[1]), ey * to.p[2] + (to.ortho ? to.p[3] : ez * to.p[3]), ez,
            to.ortho ? 1.0f : -ez};
}

// Whether the fog factor varies by at most 1/16 of a color step between two eye depths. The corners of a billboard
// often differ by one unit, because the game rounds them.
inline bool one_fog(const State& state, const GlesRasterPlan& raster, float near, float far) {
    const Projection projection(state);
    if (!projection.ortho && !(near < 0 && far < 0)) return false;
    const auto factor = [&](float z) {
        const float depth = (z * projection.p[4] + projection.p[5]) / (projection.ortho ? 1.0f : -z);
        return fog_factor(raster.fog, raster.depth_range[1] + depth * (raster.depth_range[1] - raster.depth_range[0]));
    };
    return std::fabs(factor(near) - factor(far)) <= 1.0f / 4096;
}

// Whether the projected box lies beyond one clip plane. m: 3x4 rows. Non-finite values never cull.
inline bool outside_clip(const State& state, const float* m, const Box& box) {
    if (state.xf(xf_clip_disable)) return false;
    const Projection projection(state);
    unsigned common = 0x3f;
    for (unsigned c = 0; c < 8 && common; ++c) {
        const auto corner = project_corner(m, projection, box, c);
        const float cz = 2 * (corner.eye_z * projection.p[4] + projection.p[5]);
        // For geometry at the edge that the GPU might still rasterize.
        const float w = corner.w + std::fabs(corner.w) * 1e-4f;
        unsigned out = 0;
        if (corner.x < -w) out |= 1;
        if (corner.x > w) out |= 2;
        if (corner.y < -w) out |= 4;
        if (corner.y > w) out |= 8;
        if (cz + corner.w < -w) out |= 16;
        if (cz + corner.w > w) out |= 32;
        common &= out;
    }
    return common != 0;
}
inline bool outside_clip(const State& state, unsigned row, const Box& box) {
    float m[12];
    std::memcpy(m, state.xf_data() + row * 4, sizeof m);
    return outside_clip(state, m, box);
}

inline // In object space, dequantized as conversion does; false for larger draws and per-vertex matrices.
    bool position_box(const State& state, const Draw& draw, MemoryReader& memory, ArrayViews& views, Box& out) {
    const auto& position = draw.layout.position;
    if (draw.merged() || position.mode == AttributeMode::none || position.format > 4 || draw.vertex_count < 3 ||
        draw.vertex_count > 64)
        return false;
    for (bool explicit_index : draw.layout.matrix_indices)
        if (explicit_index) return false;
    const unsigned row = state.matrix_index(0);
    if (row > 61 || draw.vertices.size < std::size_t{draw.vertex_count} * draw.layout.stride) return false;
    const unsigned size = position.format < 2 ? 1 : position.format < 4 ? 2 : 4;
    const bool direct = position.mode == AttributeMode::direct;
    MemoryArrayView array;
    std::uint32_t stride = 0;
    if (!direct) {
        array = views.of(memory, state.cp(0xa0));
        stride = state.cp(0xb0) & 255;
        if (!array.bytes.data || (array.native_unit && !array.host_order && array.native_unit != size)) return false;
    }
    const bool native = array.host_order ? size > 1 : array.native_unit != 0;
    const float scale = fraction_scale(position.format < 2 && !draw.layout.byte_dequant ? 0 : position.fraction_bits);
    const auto component = [&](const std::uint8_t* b) {
        switch (position.format) {
        case 0: return b[0] * scale;
        case 1: return static_cast<std::int8_t>(b[0]) * scale;
        case 2:
        case 3: {
            std::uint16_t word;
            if (native) std::memcpy(&word, b, 2);
            else word = static_cast<std::uint16_t>(b[0] << 8 | b[1]);
            return (position.format == 3 ? int{static_cast<std::int16_t>(word)} : int{word}) * scale;
        }
        default: {
            std::uint32_t word;
            if (native) std::memcpy(&word, b, 4);
            else word = std::uint32_t{b[0]} << 24 | std::uint32_t{b[1]} << 16 | std::uint32_t{b[2]} << 8 | b[3];
            float value;
            std::memcpy(&value, &word, 4);
            return value;
        }
        }
    };
    const std::size_t bytes = std::size_t{size} * position.components;
    const float z = position.components == 3 ? INFINITY : 0.0f;
    Box box{{INFINITY, INFINITY, z, -INFINITY, -INFINITY, -z}};
    if (position.format == 4 && position.components == 3 && !direct && (!native || !(stride & 3))) {
        const FloatArray floats{array.bytes, stride, native, draw.vertices.data, draw.layout.stride, draw.vertex_count};
        const auto read =
            position.mode == AttributeMode::index16 ? floats.gather<2, 3>(&box) : floats.gather<1, 3>(&box);
        if (read != draw.vertex_count) return false;
        out = box;
        return true;
    }
    for (std::size_t v = 0; v < draw.vertex_count; ++v) {
        const auto* data = draw.vertices.data + v * draw.layout.stride;
        if (!direct) {
            const bool short_index = position.mode == AttributeMode::index16;
            const unsigned element = short_index ? unsigned{data[0]} << 8 | data[1] : data[0];
            if (element == (short_index ? 0xffffu : 0xffu)) return false;
            const std::uint64_t at = std::uint64_t{element} * stride;
            if (at > array.bytes.size || bytes > array.bytes.size - at || (native && (at & (size - 1)))) return false;
            data = array.bytes.data + at;
        }
        for (unsigned k = 0; k < position.components; ++k) {
            const float value = component(data + size * k);
            box[k] = std::min(box[k], value);
            box[3 + k] = std::max(box[3 + k], value);
        }
    }
    out = box;
    return true;
}

// True when W > 0 at every corner and the box's screen bounds miss the scissor. Lines and points widen past their
// positions, so they are not judged.
bool misses_scissor(const State& state, const Draw& draw, MemoryReader& memory, ArrayViews& views);
// Whether a quad of eye positions replaces colour and alpha in every pixel of its scissor.
bool covers_scissor(const State& state, const std::uint8_t* eyes, std::uint32_t count, std::uint32_t index_count,
                    std::size_t stride, const DirectRasterState& s);
}
