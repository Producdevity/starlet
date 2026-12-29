#pragma once

#include "copy_rules.hpp"
#include "gl_util.hpp"
#include "starlet/gx/draw.hpp"

#include <array>

namespace starlet::gx::gl {

struct GpuTraits {
    static GpuTraits query();
    FramebufferFetch fetch = FramebufferFetch::none;
    // Panfrost's glReadPixels converts on the CPU and waits for the GPU at each call, so readbacks there use a compute
    // pass. On Mali glReadPixels is faster.
    bool compute_readback = false;
    std::array<GLint, 2> max_viewport{};
    unsigned draw_targets = merged_targets; // Of a strip pass, up to strip_targets.
};
}
