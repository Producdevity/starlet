#pragma once

#include "efb_shape.hpp"
#include "efb_surfaces.hpp"
#include "pass_context.hpp"

#include <array>
#include <cstdint>

namespace starlet::gx::gl {

// Reads the EFB back. GL thread.
class EfbReader {
public:
    EfbReader(const EfbShape& efb, EfbSurfaces& surfaces, PassContext& passes)
        : efb_(efb), surfaces_(surfaces), passes_(passes) {}
    // In EFB pixels, of the bound EFB target or a packed copy of it.
    void read_pixels(int x, int y, int width, int height, std::uint8_t* pixels) const;
    // In EFB pixels, as RGB8 through the staging target.
    void read_depth(int x, int y, int width, int height, std::uint8_t* pixels);
    // Packs D24 depth as RGB8, in rendered pixels; with_color writes the colour to a second target.
    void pack(GLuint target, int x, int y, int width, int height, int scale = 1, bool with_color = false,
              GLuint depth_texture = 0, GLuint color_texture = 0);
    void destroy();

private:
    const EfbShape& efb_;
    EfbSurfaces& surfaces_;
    PassContext& passes_;
    // Without and with colour.
    std::array<GLuint, 2> programs_{};
    std::array<GLint, 2> positions_{{-1, -1}};
};
}
