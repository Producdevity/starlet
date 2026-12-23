#pragma once
#include "starlet/gx/pixel.hpp"

namespace starlet::gx {
// Reads the same 24 stored bits in the other format. Colours are the renderer's RGBA8 values.
PixelColor reinterpret_efb_color(PixelColor, PixelFormat from, PixelFormat to);
std::string_view efb_format_glsl();
}
