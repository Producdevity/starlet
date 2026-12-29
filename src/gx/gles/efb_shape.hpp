#pragma once

#include "starlet/gx/gles/renderer.hpp"

namespace starlet::gx::gl {

// In EFB pixels, and of the render targets, which hold one pixel per divisor x divisor EFB pixels. The strip is the
// rows below the displayed frame.
struct EfbShape {
    explicit EfbShape(const GlesLimits& limits)
        : height(limits.efb.height), strip_height(limits.efb.strip_height()), divisor(limits.render_divisor) {}
    int width = EfbLayout::width, height, strip_height, divisor;
    int render_width = width / divisor, render_height = height / divisor, render_strip_height = strip_height / divisor;
};
}
