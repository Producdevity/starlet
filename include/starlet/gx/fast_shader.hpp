#pragma once

#include "starlet/gx/depth.hpp"
#include "starlet/gx/indirect.hpp"

#include <string>

namespace starlet::gx {

// TEV in mediump float, with the hardware's filtering and GL blending; GX's 8-bit rounding and dither
// are not reproduced. The program takes generate_transform_glsl's outputs.
// batched: TEV registers come from the vertices. affine: coordinates used without division by Q.
// fog: type | orthographic << 3 | range << 4. zero_alpha: see batched_zero_alpha_exact. vertex_fog: the fog
// factor comes from the vertices.
// wide_registers: registers that can leave 0..255, bit 2i the colour of register i and 2i + 1 its alpha.
// biased_maps: maps with an LOD bias uniform. Mali r20 runs an extra GPU job per draw for each such program.
std::string fast_fragment_source(const TevPipeline&, const IndirectSnapshot&, std::uint8_t maps,
                                 bool early_depth, bool constant_alpha, bool batched = false, std::uint8_t affine = 0,
                                 std::uint8_t fog = 0, std::uint8_t wide_registers = 0, const ZTextureProgram& = {},
                                 bool zero_alpha = false, bool vertex_fog = false, std::uint8_t biased_maps = 0xff);
// The fog factor at window depth z, a highp float expression: statements declare fogX, factor is an
// expression of it. fog as for fast_fragment_source.
struct FastFogGlsl { std::string statements, factor; };
FastFogGlsl fast_fog_glsl(std::uint8_t fog, const std::string& z);
// Whether fast_fragment_source tests alpha at all.
bool fast_alpha_test(const TevPipeline&);

} // namespace starlet::gx
