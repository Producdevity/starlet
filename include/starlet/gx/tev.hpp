#pragma once

#include "starlet/gx/state.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace starlet::gx {

enum class TevColorInput : std::uint8_t {
    prev_rgb, prev_alpha, reg0_rgb, reg0_alpha, reg1_rgb, reg1_alpha, reg2_rgb, reg2_alpha,
    texture_rgb, texture_alpha, raster_rgb, raster_alpha, one, half, konst, zero
};
enum class TevAlphaInput : std::uint8_t { prev, reg0, reg1, reg2, texture, raster, konst, zero };
enum class TevOperation : std::uint8_t {
    add = 0, subtract = 1, r8_gt = 8, r8_eq, gr16_gt, gr16_eq, bgr24_gt, bgr24_eq, rgb8_gt, rgb8_eq
};
enum class TevBias : std::uint8_t { zero, add_half, subtract_half };
enum class TevScale : std::uint8_t { one, two, four, half };
enum class TevRegister : std::uint8_t { previous, reg0, reg1, reg2 };
enum class TevCompare : std::uint8_t { never, less, equal, less_equal, greater, not_equal, greater_equal, always };
enum class TevAlphaLogic : std::uint8_t { and_, or_, xor_, xnor };
enum class TevRaster : std::uint8_t { color0 = 0, color1 = 1, zero = 7 };
enum class TevKonstKind : std::uint8_t { fraction, rgb, component };

struct TevKonstSelection {
    TevKonstKind kind = TevKonstKind::fraction;
    std::uint8_t index = 0; // fraction: the value (8 - index) / 8. Otherwise the K register.
    std::uint8_t component = 0;
};

template<class Input> struct TevEquation {
    std::array<Input, 4> inputs{};
    TevOperation operation = TevOperation::add;
    TevBias bias = TevBias::zero;
    TevScale scale = TevScale::one;
    bool clamp = false;
    TevRegister destination = TevRegister::previous;
};

struct TevStage {
    TevEquation<TevColorInput> color;
    TevEquation<TevAlphaInput> alpha;
    TevKonstSelection color_konst;
    TevKonstSelection alpha_konst;
    std::array<std::uint8_t, 4> texture_swap{{0, 1, 2, 3}};
    std::array<std::uint8_t, 4> raster_swap{{0, 1, 2, 3}};
    TevRaster raster = TevRaster::zero;
    std::uint8_t texture_map = 0;
    std::uint8_t texture_coord = 0;
    bool texture_enabled = false;
};

// constant_texture: the stage reads a texture input with its lookup disabled and gets
// TevPipeline::disabled_texture.
struct TevInputUse { bool texture = false; std::uint8_t raster_mask = 0; bool constant_texture = false; };
// For a validated stage. An alpha equation that compares colours ignores its A and B inputs, so they
// do not count.
TevInputUse tev_input_use(const TevStage&);

struct TevPipeline {
    std::array<TevStage, 16> stages{};
    std::uint8_t stage_count = 1;
    std::array<TevCompare, 2> alpha_compare{{TevCompare::always, TevCompare::always}};
    TevAlphaLogic alpha_logic = TevAlphaLogic::and_;
    // ZTexture's op and type. With one active the last stage's lookup is the Z texel, which TEV cannot
    // read (GX manual 9.12).
    std::uint8_t z_texture_op = 0, z_texture_type = 0;
    // What a texture input reads with its lookup disabled: 255, or 0 when genMode has no texture
    // coordinates. Taken from Dolphin; the second case is unverified.
    std::uint8_t disabled_texture = 255;
};
// Whether a TEV input or the Z texture uses the stage's lookup.
bool tev_stage_samples(const TevPipeline&, unsigned stage);

using TevColor = std::array<std::uint8_t, 4>;
using TevSignedColor = std::array<std::int16_t, 4>;
struct TevUniforms {
    std::array<TevSignedColor, 4> registers{};
    std::array<TevColor, 4> konst{};
    std::array<std::uint8_t, 2> alpha_reference{};
    std::uint32_t z_texture_bias = 0; // BP 0xF4 while a Z texture is active, else 0.
};
inline bool operator==(const TevUniforms& a, const TevUniforms& b) {
    return a.registers == b.registers && a.konst == b.konst && a.alpha_reference == b.alpha_reference &&
           a.z_texture_bias == b.z_texture_bias;
}

struct TevMaterial {
    const TevPipeline pipeline;
    const TevUniforms uniforms;
    const std::uint64_t state_revision;
};

enum class TevError { none, unsupported_state, invalid_pipeline, invalid_uniform, missing_input, unsupported_arithmetic };
struct TevStatus {
    TevError error = TevError::none;
    std::string message;
    explicit operator bool() const { return error == TevError::none; }
};
struct TevCapture {
    TevStatus status;
    std::shared_ptr<const TevMaterial> material;
    explicit operator bool() const { return static_cast<bool>(status); }
};

// Copies the TEV registers out of the state. Bump paths are errors here; capture_indirect has the rest.
TevCapture capture_tev(const State& state);
// capture_tev's uniforms, without pipeline validation.
TevUniforms capture_tev_uniforms(const State& state);

// The hardware's exact TEV rounding is unknown; docs/GX-model.md has the candidate's rules.
enum class TevArithmeticModel : std::uint8_t { fixed8_candidate_v1 = 1 };

struct TevInputs {
    std::array<TevColor, 16> texture{}; // Per stage, before its swap.
    std::array<TevColor, 2> raster{};   // Before the swap.
    std::uint16_t texture_valid = 0;
    std::uint8_t raster_valid = 0;
};
struct TevEvaluation {
    TevStatus status;
    std::array<TevSignedColor, 4> registers{};
    TevColor color{};
    bool alpha_pass = false;
    explicit operator bool() const { return static_cast<bool>(status); }
};
TevEvaluation evaluate_tev(const TevPipeline&, const TevUniforms&, const TevInputs&, TevArithmeticModel);

struct TevShader {
    TevStatus status;
    // Versioned; leaves out uniforms and inactive stages.
    std::vector<std::uint8_t> key;
    // GLSL uniforms, ivec4 gxTevEvaluate(ivec4 texture[16], ivec4 raster[2]) and
    // bool gxTevAlphaPass(int alpha), all in 0..255.
    std::string functions;
    // A complete test shader that takes the texture and raster inputs as uniforms.
    std::string fragment;
    explicit operator bool() const { return static_cast<bool>(status); }
};
TevShader generate_tev_shader(const TevPipeline&, TevArithmeticModel, bool include_source = true);

} // namespace starlet::gx
