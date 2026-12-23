#pragma once

#include "starlet/gx/raster.hpp"

namespace starlet::gx {

struct EfbClear {
    EfbLayout efb;
    RasterRect rectangle;
    // The part below the frame, in the strip target with a lower-left origin; empty if none.
    RasterRect strip_rectangle;
    std::array<std::array<std::uint8_t, 4>, 16> tile{};
    bool color_write = false, alpha_write = false, rgba6 = false;
    bool depth_write = true;
    std::uint32_t depth = 0xffffff;
};
// tile: the 4x4 dither pattern as RGBA8 storage values, top row first.
EfbClear plan_efb_clear(const State&, int x, int y, int width, int height,
                       std::array<std::uint8_t, 4> color);
EfbClear plan_copy_clear(const State&, RasterRect);
class EfbClearBackend {
public:
    virtual ~EfbClearBackend() = default;
    virtual void clear_efb(const EfbClear&) = 0;
};

} // namespace starlet::gx
