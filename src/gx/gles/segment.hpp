#pragma once

#include "geometry_draw.hpp"
#include "program.hpp"
#include "starlet/gx/direct.hpp"
#include "starlet/gx/gles/direct.hpp"
#include "uniforms.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace starlet::gx::gl {

// Streamed vertices of one format.
struct VertexRun {
    StreamFormat format;
    std::uint32_t base = 0, vertices = 0;
};

// Offsets in the segment's uniforms. post is no_block for programs without GXPost.
constexpr std::uint32_t no_block = ~0u;
struct UniformBlocks {
    std::uint32_t matrices = 0, shared = 0, post = no_block;
    bool operator==(const UniformBlocks& o) const {
        return matrices == o.matrices && shared == o.shared && post == o.post;
    }
    bool operator!=(const UniformBlocks& o) const { return !(*this == o); }
};

struct DrawRecord {
    Program* program;
    bool resident; // Draws geometry instead of the segment run.
    GeometryDraw geometry;
    std::uint32_t state;
    UniformBlocks blocks;
    std::uint32_t run, first, count, low, high;
    std::array<GLuint, 8> textures, samplers;
    std::array<std::uint32_t, 3> latches;
    // instance_offset is into the segment's uniforms.
    std::uint32_t instances = 0, instance_offset = 0;
    std::uint16_t uniform_changes = 0xffff;
    std::uint8_t texture_changes = 0xff;
    bool raster_changed = true;
};

struct StateGroups {
    std::uint64_t raster = 0, textures = 0, tev = 0;
};

struct DrawStateRecord {
    std::uint32_t raster = 0;
    const DirectTextureState* textures = nullptr;
    TevUniforms tev;
    StateGroups groups;
    bool expanded = false;
};

struct DrawStateView {
    const DirectRasterState& raster_state;
    const TevUniforms& tev;
    const decltype(DirectRasterState::raster)& raster;
    const decltype(DirectRasterState::pixel_controls)& pixel_controls;
    const decltype(DirectRasterState::alpha_write)& alpha_write;
    const decltype(DirectRasterState::constant_alpha)& constant_alpha;
    const decltype(DirectTextureState::coordinate_scale)& coordinate_scale;
    const decltype(DirectTextureState::image_size)& image_size;
    const decltype(DirectTextureState::indirect_scale)& indirect_scale;
    const decltype(DirectTextureState::sampler_lod)& sampler_lod;
    const decltype(DirectTextureState::indirect_rows)& indirect_rows;
    const decltype(DirectTextureState::textures)& textures;
    DrawStateView(const DirectRasterState& r, const DirectTextureState& t, const TevUniforms& v)
        : raster_state(r), tev(v), raster(r.raster), pixel_controls(r.pixel_controls), alpha_write(r.alpha_write),
          constant_alpha(r.constant_alpha), coordinate_scale(t.coordinate_scale), image_size(t.image_size),
          indirect_scale(t.indirect_scale), sampler_lod(t.sampler_lod), indirect_rows(t.indirect_rows),
          textures(t.textures) {}
};

enum UniformChange : std::uint16_t {
    tev_colors = 1,
    alpha_reference = 2,
    z_bias = 4,
    constant_alpha = 8,
    fog_parameters = 16,
    coordinate_scales = 32,
    indirect = 64,
    lod_bias = 128
};

// Draws recorded on one thread and executed on the GL thread. before runs first, then the draws, then after (deletions
// of objects they used).
struct Segment {
    std::vector<std::function<void()>> before, after;
    std::vector<Program*> warm;
    std::vector<DrawRecord> records;
    std::vector<DrawStateRecord> states;
    std::vector<DirectRasterState> raster_states;
    std::vector<std::shared_ptr<const void>> plans;
    std::vector<VertexRun> runs;
    std::vector<std::uint8_t> vertices;
    UniformBytes dynamic_vertices;
    UniformBytes uniforms;
    std::vector<std::uint32_t> indices;
    bool drop = false;
    std::optional<GlesDirect::StripTile> tile;
    const auto& raster(const DrawRecord& r) const { return raster_states[states[r.state].raster].raster; }
    // Recording thread: marks what each record changes from the ones before it. number: of this segment.
    void mark_changes(std::uint64_t number);
    void clear();
};

// Any thread. Executed segments, kept for the capacity of their vectors.
class SegmentPool {
public:
    std::shared_ptr<Segment> take();
    void give_back(std::shared_ptr<Segment> segment);

private:
    std::mutex mutex_;
    std::vector<std::shared_ptr<Segment>> segments_;
};
}
