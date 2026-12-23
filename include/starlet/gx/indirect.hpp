#pragma once

#include "starlet/gx/tev.hpp"

namespace starlet::gx {

struct IndirectLookup {
    std::uint8_t map = 0, coordinate = 0, shift_s = 0, shift_t = 0;
};
struct IndirectStage {
    std::uint8_t lookup = 0, matrix = 0, bias = 0; // matrix 0: no offset; 1..3: a static matrix.
    // Of the regular coordinate, before the offset: 0 none, 1..5 modulo 256..16 texels, 6 zero.
    std::uint8_t wrap_s = 0, wrap_t = 0;
    std::uint8_t format = 0; // Of the offset: 0 all 8 bits, 1..3 the low 5, 4 or 3 with a bias of 1.
    std::uint8_t lod_unmodified = 0; // 1: LOD from the coordinate before wrapping and offset.
};
struct IndirectMatrix {
    std::array<std::array<std::int32_t, 4>, 2> rows{}; // Three signed 11-bit coefficients and the exponent.
};
struct IndirectSnapshot {
    std::array<IndirectLookup, 4> lookups{};
    std::array<IndirectStage, 16> stages{};
    std::array<IndirectMatrix, 3> matrices{};
    std::uint8_t lookup_mask = 0;
    std::uint64_t state_revision = 0;
};
struct IndirectCapture {
    TevStatus status;
    std::shared_ptr<const IndirectSnapshot> snapshot;
    explicit operator bool() const { return static_cast<bool>(status); }
};
// Feedback, bump alpha and dynamic matrices are errors.
IndirectCapture capture_indirect(const State&, const TevPipeline&);

// S17.7; the hardware's exact rounding is unknown.
std::array<std::int32_t, 2> evaluate_indirect_offset(const IndirectMatrix&, TevColor, std::uint8_t bias,
                                                   std::uint8_t format = 0);
// GLSL of gxIndirectOffset's sample argument and of its bias, which the shader subtracts.
std::string indirect_sample_glsl(const IndirectStage&, const std::string& sample);
std::string indirect_bias_glsl(const IndirectStage&);
const char* indirect_offset_glsl();
// Whether the stage needs an S17.7 coordinate.
inline bool indirect_coordinate(const IndirectStage& s) { return s.matrix || s.wrap_s || s.wrap_t; }
inline bool indirect_coordinates(const IndirectSnapshot& snapshot) {
    for (const auto& s : snapshot.stages) if (indirect_coordinate(s)) return true;
    return false;
}
// GLSL of the regular S17.7 coordinate base, an ivec2 expression, after wrapping.
std::string indirect_wrap_glsl(const IndirectStage&, const std::string& base);

} // namespace starlet::gx
