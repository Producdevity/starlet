#include "gpu_traits.hpp"

#include <algorithm>
#include <cstring>

namespace starlet::gx::gl {

GpuTraits GpuTraits::query() {
    GpuTraits gpu;
    GLint extensions = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &extensions);
    for (GLint i = 0; i < extensions; ++i) {
        const auto* name = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, i));
        if (name && !std::strcmp(name, "GL_EXT_shader_framebuffer_fetch")) gpu.fetch = FramebufferFetch::ext;
        if (name && !std::strcmp(name, "GL_ARM_shader_framebuffer_fetch") && gpu.fetch == FramebufferFetch::none)
            gpu.fetch = FramebufferFetch::arm;
    }
    if (const auto* name = reinterpret_cast<const char*>(glGetString(GL_RENDERER)))
        gpu.compute_readback = std::strstr(name, "Panfrost") != nullptr;
    glGetIntegerv(GL_MAX_VIEWPORT_DIMS, gpu.max_viewport.data());
    GLint draw_buffers = 0, attachments = 0;
    glGetIntegerv(GL_MAX_DRAW_BUFFERS, &draw_buffers);
    glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS, &attachments);
    gpu.draw_targets =
        unsigned(std::clamp(std::min(draw_buffers, attachments), GLint(merged_targets), GLint(strip_targets)));
    return gpu;
}
}
