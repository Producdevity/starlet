#include "line_point_setup.hpp"
#include "projection.hpp"

#include <stdexcept>

namespace starlet::gx::gl {

LinePointSetup line_point_setup(const State& state, const DirectProgram& plan, std::uint8_t primitive) {
    LinePointSetup setup;
    const Projection projection(state);
    setup.projection = projection.p;
    setup.orthographic = projection.ortho;
    setup.viewport_x = xf_float(state, xf_viewport);
    setup.viewport_y = xf_float(state, xf_viewport + 1);
    const bool points = primitive == 0xb8;
    const auto sizes = state.bp(0x22);
    setup.size = static_cast<float>((sizes >> (points ? 8 : 0)) & 255) / 6;
    const float amount = line_point_texture_offset((sizes >> (points ? 19 : 16)) & 7);
    if (!amount) return setup;
    const auto& transform = plan.transform;
    std::array<bool, 8> used{};
    for (unsigned i = 0; i < transform.texgen_count; ++i) {
        if (!((state.bp(static_cast<std::uint8_t>(0x30 + 2 * i)) >> (points ? 19 : 18)) & 1)) continue;
        const auto& g = transform.texgens[i];
        if (g.type != 0 || g.source_row < 5 || g.source_row > 12 || g.projected || g.normalize || g.input_abc1)
            throw std::runtime_error(
                "GX line and point texture offsets need an affine texgen from a texture coordinate");
        float m[8], q[12];
        std::memcpy(m, state.xf_data() + state.matrix_index(static_cast<std::uint8_t>(1 + i)) * 4, sizeof m);
        float a = m[0], b = m[1], c = m[4], d = m[5];
        if (transform.dual_texture) {
            std::memcpy(q, state.xf_data() + 0x500 + g.post_row * 4, sizeof q);
            if (q[8] || q[9])
                throw std::runtime_error("GX line and point texture offsets need an affine post-transform");
            const float pa = q[0] * a + q[1] * c, pb = q[0] * b + q[1] * d, pc = q[4] * a + q[5] * c,
                        pd = q[4] * b + q[5] * d;
            a = pa;
            b = pb;
            c = pc;
            d = pd;
        }
        const float det = a * d - b * c;
        if (!std::isfinite(det) || !det)
            throw std::runtime_error("GX line and point texture offsets need an invertible texgen");
        const std::array<float, 4> offset{{d * amount / det, -c * amount / det, -b * amount / det, a * amount / det}};
        const unsigned input = g.source_row - 5u;
        if (used[input] && setup.offsets[input] != offset)
            throw std::runtime_error("GX line and point texture offsets disagree on a shared input coordinate");
        used[input] = true;
        setup.offsets[input] = offset;
    }
    return setup;
}
}
