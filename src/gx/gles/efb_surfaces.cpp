#include "efb_surfaces.hpp"

#include <stdexcept>
#include <utility>

namespace starlet::gx::gl {

void EfbSurfaces::create() {
    glGenFramebuffers(1, &framebuffer);
    pass_.bind(GL_FRAMEBUFFER, framebuffer);
    glGenTextures(1, &color);
    glBindTexture(GL_TEXTURE_2D, color);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, efb_.render_width, efb_.render_height);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    glGenTextures(1, &depth);
    glBindTexture(GL_TEXTURE_2D, depth);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_DEPTH_COMPONENT24, efb_.render_width, efb_.render_height);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        throw std::runtime_error("GX RGBA8/D24 EFB allocation failed");
    // A frame of all 528 rows leaves no strip.
    if (efb_.strip_height) {
        glGenFramebuffers(1, &strip_framebuffer);
        pass_.bind(GL_FRAMEBUFFER, strip_framebuffer);
        glGenTextures(1, &strip_color);
        glBindTexture(GL_TEXTURE_2D, strip_color);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, efb_.render_width, efb_.render_strip_height);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, strip_color, 0);
        glGenTextures(1, &strip_depth);
        glBindTexture(GL_TEXTURE_2D, strip_depth);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_DEPTH_COMPONENT24, efb_.render_width, efb_.render_strip_height);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, strip_depth, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            throw std::runtime_error("EFB strip allocation failed");
        glClearColor(0, 0, 0, 1);
        glClearDepthf(1);
        pass_.clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }
    pass_.bind(GL_FRAMEBUFFER, framebuffer);
}

void EfbSurfaces::create_color_framebuffer() {
    glGenFramebuffers(1, &color_framebuffer);
    pass_.bind(GL_FRAMEBUFFER, color_framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        throw std::runtime_error("EFB color-only framebuffer is incomplete");
}

void EfbSurfaces::create_staging() {
    if (staging) return;
    glActiveTexture(GL_TEXTURE0);
    glBindSampler(0, 0);
    glGenTextures(1, &staging);
    glBindTexture(GL_TEXTURE_2D, staging);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, efb_.width, efb_.height);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    glGenFramebuffers(1, &staging_framebuffer);
    pass_.bind(GL_FRAMEBUFFER, staging_framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, staging, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        throw std::runtime_error("native display-copy framebuffer is incomplete");
    gl_check("native display-copy surface");
}

void EfbSurfaces::attach_color() {
    pass_.bind(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    pass_.end();
    if (!color_framebuffer) return;
    pass_.bind(GL_FRAMEBUFFER, color_framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
}

void EfbSurfaces::attach_depth() {
    pass_.bind(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
    pass_.end();
}

void EfbSurfaces::open_offscreen() {
    if (!spare_color_) {
        glGenTextures(1, &spare_color_);
        glBindTexture(GL_TEXTURE_2D, spare_color_);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, efb_.render_width, efb_.render_height);
        glGenTextures(1, &spare_depth_);
        glBindTexture(GL_TEXTURE_2D, spare_depth_);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_DEPTH_COMPONENT24, efb_.render_width, efb_.render_height);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
    }
    swap_offscreen();
}

void EfbSurfaces::close_offscreen() { swap_offscreen(); }

void EfbSurfaces::swap_offscreen() {
    std::swap(color, spare_color_);
    std::swap(depth, spare_depth_);
    attach_color();
    attach_depth();
}

void EfbSurfaces::blit(const RasterRect& rectangle, int x0, int y0, int x1, int y1, GLenum filter) {
    const auto r = divide_rect(rectangle, efb_.divisor);
    glBlitFramebuffer(r.x, r.y, r.x + r.width, r.y + r.height, x0, y0, x1, y1, GL_COLOR_BUFFER_BIT, filter);
    pass_.drawn();
}

void EfbSurfaces::destroy() {
    for (const auto name : {framebuffer, color_framebuffer, strip_framebuffer, staging_framebuffer})
        if (name) glDeleteFramebuffers(1, &name);
    for (const auto texture : {color, depth, strip_color, strip_depth, staging, spare_color_, spare_depth_})
        if (texture) glDeleteTextures(1, &texture);
}
}
