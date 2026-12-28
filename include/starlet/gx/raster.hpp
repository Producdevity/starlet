#pragma once

#include "starlet/gx/state.hpp"

namespace starlet::gx {

struct RasterRect {
    int x = 0, y = 0, width = 0, height = 0;
};
inline bool operator==(const RasterRect& a, const RasterRect& b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}
// Each edge rounds down on its own, so rectangles that share an edge neither overlap nor leave a gap.
inline RasterRect divide_rect(const RasterRect& r, int divisor) {
    const auto edge = [divisor](int v) { return (v < 0 ? v - divisor + 1 : v) / divisor; };
    const int x = edge(r.x), y = edge(r.y);
    return {x, y, edge(r.x + r.width) - x, edge(r.y + r.height) - y};
}
struct RasterViewport {
    std::array<float, 6> xf{}; // sx, sy, sz, ox, oy, oz; depths in GX units.
    double left = 0, top = 0, width = 0, height = 0;
};
struct RasterScale {
    std::array<std::uint32_t, 2> words{};
    std::uint32_t s = 1, t = 1;
};
struct RasterSnapshot {
    EfbLayout efb;
    RasterViewport viewport;
    RasterRect scissor; // GLES lower-left origin.
    // The scissor lies wholly in the EFB rows below the frame.
    bool strip = false;
    // The scissor crosses into the rows below the frame. viewport and scissor cover the frame's part,
    // strip_scissor the rest.
    bool split = false;
    RasterRect strip_scissor;
    std::array<int, 2> quad_offset{};
    std::array<std::uint32_t, 2> scissor_words{};
    std::array<RasterScale, 8> coordinates{};
    std::uint32_t gen_mode = 0, line_point = 0;
    std::uint32_t z_mode = 0, color_mode = 0, destination_alpha = 0, pixel_control = 0;
    std::uint32_t field_mask = 0, texture_field_mode = 0;
    std::array<std::uint32_t, 2> z_texture{};
    std::array<std::uint32_t, 11> fog{}; // BP 0xe8..0xf2.
    std::uint64_t state_revision = 0;
};
enum class RasterError { none, invalid_viewport, unsupported_state, guard_band };
struct RasterStatus {
    RasterError error = RasterError::none;
    std::string message;
    explicit operator bool() const { return error == RasterError::none; }
};
struct RasterCapture {
    RasterStatus status;
    std::shared_ptr<const RasterSnapshot> snapshot;
    explicit operator bool() const { return static_cast<bool>(status); }
};

RasterCapture capture_raster(const State&);

struct GlesRasterPlan {
    RasterRect viewport, scissor;
    bool strip = false; // Draws into the target for EFB rows below the frame.
    // Also draws into that target, with strip_viewport and strip_scissor.
    bool split = false;
    RasterRect strip_viewport, strip_scissor;
    bool blend = false, color_write = false, depth_test = false, depth_write = false, early_depth = false;
    std::array<float, 2> depth_range{{0, 1}};
    std::uint8_t depth_compare = 7;
    std::uint8_t source_factor = 0, destination_factor = 0;
    std::uint8_t cull = 0; // BP encoding: back=1, front=2, both=3.
    // Only plan_gles_raster_fast sets the fields from here on.
    bool subtract = false, blend_alpha = false, alpha_write = false;
    // With constant alpha GX blends with the TEV alpha but stores the constant.
    // premultiply: the fragment applies the source factor itself, 1 TEV alpha, 2 one minus it.
    // tev_alpha: the fragment outputs the TEV alpha. alpha_factors: 0 as color, 1 source only, 2 zero.
    std::uint8_t premultiply = 0, alpha_factors = 0;
    bool tev_alpha = false;
    struct Fog {
        std::uint8_t type = 0; // fsel: 0 none, 2 linear, 4 exp, 5 exp2, 6 reverse exp, 7 reverse exp2.
        bool orthographic = false, range = false;
        std::array<float, 4> parameters{}; // a, b, shift, c
        std::array<float, 3> color{};
        float center = 0;
        std::array<float, 10> table{}; // Range factors at 32-pixel steps from the center.
    } fog;
};
inline bool operator==(const GlesRasterPlan::Fog& a, const GlesRasterPlan::Fog& b) {
    return a.type == b.type && a.orthographic == b.orthographic && a.range == b.range && a.parameters == b.parameters &&
           a.color == b.color && a.center == b.center && a.table == b.table;
}
inline bool operator==(const GlesRasterPlan& a, const GlesRasterPlan& b) {
    return a.viewport == b.viewport && a.scissor == b.scissor && a.strip == b.strip && a.split == b.split &&
           a.strip_viewport == b.strip_viewport && a.strip_scissor == b.strip_scissor && a.blend == b.blend &&
           a.color_write == b.color_write && a.depth_test == b.depth_test && a.depth_write == b.depth_write &&
           a.early_depth == b.early_depth && a.depth_range == b.depth_range && a.depth_compare == b.depth_compare &&
           a.source_factor == b.source_factor && a.destination_factor == b.destination_factor && a.cull == b.cull &&
           a.subtract == b.subtract && a.blend_alpha == b.blend_alpha && a.alpha_write == b.alpha_write &&
           a.premultiply == b.premultiply && a.alpha_factors == b.alpha_factors && a.tev_alpha == b.tev_alpha &&
           a.fog == b.fog;
}
struct GlesRasterResult {
    RasterStatus status;
    GlesRasterPlan plan;
    explicit operator bool() const { return static_cast<bool>(status); }
};
// For a scissor reaching outside the viewport: GX draws pixels there, GL clips them.
enum class GuardBand { reject, clip_to_viewport };
// GL viewports are whole pixels.
enum class FractionalViewport { reject, round };
// RGB8 with GL blending; fog, logic and subtraction are errors. rgba6_copy: the pixel shader does the
// blending, masks, forced alpha and dither.
GlesRasterResult plan_gles_raster(const RasterSnapshot&, bool rgba6_copy = false, GuardBand = GuardBand::reject,
                                  FractionalViewport = FractionalViewport::reject);
// Stored as RGBA8 and blended by GL, without dither. Of the logic operations only copy, no-op and clear are
// supported.
GlesRasterResult plan_gles_raster_fast(const RasterSnapshot&, GuardBand = GuardBand::reject,
                                       FractionalViewport = FractionalViewport::reject);
GlesRasterPlan::Fog plan_fog(const RasterSnapshot&);
// The factor fast_fog_glsl computes at window depth z in the center column.
float fog_factor(const GlesRasterPlan::Fog&, float z);
// A window depth up to which that factor is 0 in every column, or -1.
float fog_start(const GlesRasterPlan::Fog&);
constexpr int fog_columns = 640;
// The range factor of each column of pixels, which are divisor EFB pixels wide, as std140 vec4s (GXInitFogAdjTable).
std::array<std::array<float, 4>, fog_columns> fog_range_columns(const GlesRasterPlan::Fog&, int divisor);

} // namespace starlet::gx
