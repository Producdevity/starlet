#pragma once

#include "efb_shape.hpp"
#include "gl_util.hpp"
#include "gpu_traits.hpp"
#include "starlet/gx/gles/program_builder.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <vector>

namespace starlet::gx::gl {

// programs.list stores the values.
enum class Internal : std::uint32_t {
    resident_copy = 1,
    strip_copy,
    strip_tiles,
    display_copy,
    display_present,
    rgb_copy_taps,
    rgb_copy,
    rgb_present,
    clear,
    efb_format,
    tile_pack,
    efb_pack,
    bloom,
    alpha_fill
};
inline constexpr unsigned bloom_programs = 4;
// The masked downsample, its blur, and the blur of that.
inline std::array<std::array<int, 2>, 3> bloom_sizes(const EfbShape& efb) {
    return {{{{efb.width / 4, efb.height / 4}}, {{efb.width / 4, efb.height / 4}}, {{efb.width / 8, efb.height / 8}}}};
}

inline GLuint link_pipeline(const GlesDrawPipeline& p) {
    return link_shaders({{GL_VERTEX_SHADER, p.vertex}, {GL_FRAGMENT_SHADER, p.fragment}});
}

// The programs of the renderer's own passes. Internal shaders address EFB rows from the top, as GX does.
class InternalShaders {
public:
    // direct: null until it can cache programs.
    InternalShaders(const EfbShape& efb, const GpuTraits& gpu, const std::atomic<GlesDirect*>& direct)
        : efb_(efb), gpu_(gpu), direct_(direct) {}
    // GL thread.
    GLuint link(Internal kind, std::uint32_t mode = 0, std::uint32_t count = 0) const;
    // For words from programs.list. Any thread.
    std::optional<GlesInternalPrograms::Sources> sources(const std::vector<std::uint32_t>& words) const;

private:
    GlesDrawPipeline pipeline(Internal kind, std::uint32_t mode, std::uint32_t count) const;
    const EfbShape& efb_;
    const GpuTraits& gpu_;
    const std::atomic<GlesDirect*>& direct_;
};
}
