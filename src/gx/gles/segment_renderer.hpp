#pragma once

#include "program_linker.hpp"
#include "segment.hpp"
#include "starlet/gx/gles/direct.hpp"
#include "vertex_arrays.hpp"

#include <array>
#include <atomic>
#include <cstdint>

namespace starlet::gx::gl {

// GL thread, except for report(). Draws recorded segments.
class SegmentRenderer {
public:
    SegmentRenderer(const GlesDirect::Target& target, RenderPass& pass, ProgramLinker& linker,
                    VertexArrays& vertex_arrays);
    void execute(Segment& seg);
    void destroy();
    void report(GlesDirectStats& stats) const;

private:
    struct FogRange {
        float center;
        std::array<float, 10> table;
        GLuint buffer = 0;
    };
    // Mali revalidates draw state on every call, so only changed fields are sent.
    struct GlRaster {
        bool valid = false, strip = false;
        RasterRect viewport, scissor;
        std::array<float, 2> depth_range{};
        bool depth_mask = false, depth_test = false, cull = false, blend = false, subtract = false;
        GLenum depth_func = 0, cull_face = 0, source = 0, destination = 0;
        bool blend_alpha = false;
        std::uint8_t alpha_factors = 0;
        std::array<bool, 2> color_mask{};
    } raster_;
    void draw(const Segment& seg);
    void bind_run(const VertexRun& run);
    // tile: the framebuffer of the strip tile being drawn, or 0.
    void fixed_state(bool depth, GLuint tile);
    // lower: a split draw's part in the EFB rows below the frame.
    void apply_raster(const DrawStateView& s, bool lower);
    GLuint fog_range_buffer(const GlesRasterPlan::Fog& fog);
    void apply_fast_uniforms(Program& p, const DrawStateView& s, std::uint16_t changes);
    void apply_uniforms(Program& p, const DrawStateView& s, std::uint16_t changes);
    void alpha_pass(Program& p, const DrawStateView& s);
    void end_alpha_pass(Program& p, const DrawStateView& s);
    const GlesDirect::Target& target_;
    RenderPass& pass_;
    ProgramLinker& linker_;
    VertexArrays& vertex_arrays_;
    GLuint vao_ = 0, vbo_ = 0, ibo_ = 0, ubo_ = 0, dynamic_vbo_ = 0;
    std::array<FogRange, 4> fog_ranges_{};
    unsigned next_fog_range_ = 0;
    GLuint efb_framebuffer_ = 0;
    int tile_offset_ = 0; // From the strip's columns to the tile's.
    std::uint64_t segments_ = 0, submissions_ = 0, dropped_draws_ = 0, strip_tiles_ = 0;
    std::atomic<std::uint64_t> unready_draws_{0};
};
}
