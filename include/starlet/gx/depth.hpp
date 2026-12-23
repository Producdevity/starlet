#pragma once

#include "starlet/gx/state.hpp"
#include <array>
#include <string_view>

namespace starlet::gx {

inline constexpr std::uint32_t depth_code_max = 0x00ffffff;

// BP 0xF4 and 0xF5. op: 0 off, 1 add, 2 replace. type: 0 Z8, 1 Z16, 2 Z24X8.
struct ZTexture {
    std::uint8_t op = 0, type = 0;
    std::uint32_t bias = 0; // 24 bits.
    bool active() const { return op != 0; }
};
// False for reserved values; with op off the other bits are ignored.
bool decode_z_texture(std::uint32_t bp_f4, std::uint32_t bp_f5, ZTexture&);
// The Z the depth test receives. texel: the last TEV stage's lookup before its swap table. reference: the
// rasterized Z at the centre of the pixel's 2x2 quad; replace ignores it.
std::uint32_t z_texture_depth(const ZTexture&, const std::array<std::uint8_t, 4>& texel, std::uint32_t reference);

struct ZTextureProgram {
    std::uint8_t op = 0, type = 0;
    bool depth = false; // Write gl_FragDepth.
};
// GLSL of z_texture_depth; empty for op 0. globals declares uint uGxZBias. reference goes at the start of
// main(), before any discard. depth declares highp uint gxZ from texel, a uvec4 in 0..255.
struct ZTextureGlsl { std::string globals, reference, depth; };
ZTextureGlsl z_texture_glsl(const ZTextureProgram&, const std::string& texel);

struct DepthSnapshot {
    const std::uint32_t z_mode, pixel_control;
    const std::uint64_t state_revision;
    const ZTexture z_texture;
};
enum class DepthError { none, unsupported_state, invalid_input };
struct DepthStatus {
    DepthError error = DepthError::none;
    std::string message;
    explicit operator bool() const { return error == DepthError::none; }
};
struct DepthCapture {
    DepthStatus status;
    std::shared_ptr<const DepthSnapshot> snapshot;
    explicit operator bool() const { return static_cast<bool>(status); }
};
// Linear Z24 without antialiasing, in RGB8 or RGBA6; other modes are errors.
DepthCapture capture_depth(const State&);

struct DepthDecision {
    bool color_accepted = false;
    bool depth_write = false;
    std::uint32_t depth_code = 0;
};
struct DepthResult {
    DepthStatus status;
    DepthDecision decision;
    explicit operator bool() const { return static_cast<bool>(status); }
};
// incoming and stored are Z24 codes; with a Z texture, incoming is z_texture_depth's result.
DepthResult evaluate_depth(const DepthSnapshot&, std::uint32_t incoming,
                           std::uint32_t stored, bool alpha_pass);
inline constexpr unsigned depth_glsl_version = 1;
// uvec3 gx_depth(uint incoming, uint stored, bool alpha, uvec2 controls) returns colour accepted, depth
// write and the resulting code. controls: z_mode and pixel_control, with bit 6 (early Z) clear under an
// active Z texture.
std::string_view depth_glsl();

} // namespace starlet::gx
