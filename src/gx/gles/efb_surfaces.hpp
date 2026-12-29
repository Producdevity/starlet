#pragma once

#include "efb_shape.hpp"
#include "gl_util.hpp"
#include "starlet/gx/raster.hpp"

namespace starlet::gx::gl {

// The EFB's render targets. GL thread.
struct EfbSurfaces {
    EfbSurfaces(const EfbShape& efb, RenderPass& pass) : efb_(efb), pass_(pass) {}
    // Leaves the framebuffer bound.
    void create();
    void create_color_framebuffer();
    void create_staging();
    // After color or depth changed.
    void attach_color();
    void attach_depth();
    // Exchanges colour and depth with a pair of their own until closed.
    void open_offscreen();
    void close_offscreen();
    // From the EFB target bound for reading, rows from the bottom.
    void blit(const RasterRect& rectangle, int x0, int y0, int x1, int y1, GLenum filter);
    void destroy();

    GLuint framebuffer = 0, color = 0, depth = 0;
    GLuint color_framebuffer = 0; // Without depth. 0 until created.
    GLuint strip_framebuffer = 0, strip_color = 0, strip_depth = 0;
    GLuint staging_framebuffer = 0, staging = 0; // For readbacks and conversions, at full size.

private:
    void swap_offscreen();
    const EfbShape& efb_;
    RenderPass& pass_;
    GLuint spare_color_ = 0, spare_depth_ = 0; // The EFB's own while an offscreen pass is open.
};
}
