#pragma once

#include "pass_context.hpp"
#include "starlet/gx/efb_clear.hpp"

#include <array>
#include <cstdint>

namespace starlet::gx::gl {

// An RGB8 clear writes the opaque alpha the EFB already has.
inline bool masks_channels(const EfbClear& c, bool alpha_write) {
    return c.color_write ? c.rgba6 && !alpha_write : alpha_write;
}

// Clears with a draw, for patterns and for colour or alpha alone: Mali's r20p0 glClear also writes channels the colour
// mask leaves out. GL thread.
class ClearProgram {
public:
    explicit ClearProgram(PassContext& passes) : passes_(passes) {}
    void draw(const std::array<std::array<std::uint8_t, 4>, 16>& tile);
    void destroy();

private:
    PassContext& passes_;
    GLuint program_ = 0;
    std::array<GLint, 16> colors_{};
};
}
