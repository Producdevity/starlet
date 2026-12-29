#pragma once

#include "starlet/gx/depth.hpp"
#include "starlet/gx/indirect.hpp"

#include <array>
#include <optional>
#include <string>

namespace starlet::gx {

// TEV in mediump float with GL blending, without GX's 8-bit rounding and dither.
// batched: TEV registers come from the vertices. affine: coordinates used without division by Q.
// fog: type | orthographic << 3 | range << 4. zero_alpha: see batched_zero_alpha_exact.
// wide_registers: registers that can leave 0..255, bit 2i the color of register i and 2i + 1 its alpha.
// biased_maps: maps with an LOD bias uniform. Mali r20 runs an extra GPU job per draw for each such program.
std::string fast_fragment_source(const TevPipeline&, const IndirectSnapshot&, std::uint8_t maps, bool early_depth,
                                 bool constant_alpha, bool batched = false, std::uint8_t affine = 0,
                                 std::uint8_t fog = 0, std::uint8_t wide_registers = 0, const ZTextureProgram& = {},
                                 bool zero_alpha = false, bool vertex_fog = false, std::uint8_t biased_maps = 0xff);
// Its uGxIndirectRows. An S row holds the offset's right shift in w, the T row below it the multiplier.
std::array<std::array<std::int32_t, 4>, 6> fast_indirect_rows(const std::array<std::array<std::int32_t, 4>, 6>& rows);

// The fog factor at window depth z, a highp float expression: statements declare fogX, factor uses it.
struct FastFogGlsl {
    std::string statements, factor;
};
FastFogGlsl fast_fog_glsl(std::uint8_t fog, const std::string& z);
// Whether the shader skips fog up to uGxFogStart (fog_start). Without range adjustment the branch costs more than it saves.
bool fast_fog_skips(std::uint8_t fog);
bool fast_alpha_test(const TevPipeline&);
// For alpha tests that only ask for a minimum: that alpha, 256 if none passes. No value if they always pass. Whether it
// has a value depends on the pipeline alone; the shader then reads uGxTevAlphaMinimum, half a step below it, instead of
// uGxTevAlphaRef.
std::optional<unsigned> alpha_test_minimum(const TevPipeline&, const std::array<std::uint8_t, 2>& reference);
// Whether no texture or raster color lets a fragment pass such an alpha test.
bool alpha_test_always_fails(const TevPipeline&, const TevUniforms&);

} // namespace starlet::gx
