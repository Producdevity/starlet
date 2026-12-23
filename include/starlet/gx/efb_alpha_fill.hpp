#pragma once

#include <array>
#include <cstdint>

namespace starlet::gx {

struct EfbAlphaFill {
    std::array<std::uint8_t, 4> color{};
    std::uint8_t threshold = 0;
};

// Blends the colour by its alpha over EFB pixels whose alpha exceeds the threshold, and clears their alpha.
class EfbAlphaFillBackend {
public:
    virtual ~EfbAlphaFillBackend() = default;
    virtual bool fills_by_alpha() const = 0;
    virtual void fill_by_alpha(const EfbAlphaFill&) = 0;
};

} // namespace starlet::gx
