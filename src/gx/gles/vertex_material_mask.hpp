#pragma once

#include <array>
#include <cstdint>
#include <cstring>

namespace starlet::gx::detail {

// RGBA byte masks are packed in native order together with the input bytes; this is endian-neutral.
struct VertexMaterialMask {
    std::uint32_t keep = 0xffffffffu;
    std::uint32_t replace = 0;

    VertexMaterialMask() = default;
    VertexMaterialMask(const std::array<std::uint8_t, 4>& material, bool rgb, bool alpha) {
        const auto color_mask = std::uint8_t(rgb ? 0 : 255);
        const std::array<std::uint8_t, 4> keep_bytes{{color_mask, color_mask, color_mask, std::uint8_t(alpha ? 0 : 255)}};
        std::memcpy(&keep, keep_bytes.data(), sizeof keep);
        std::memcpy(&replace, material.data(), sizeof replace);
        replace &= ~keep;
    }

    void store(std::uint8_t* out, const std::uint8_t* source) const {
        std::uint32_t color = 0xffffffffu;
        if (source) std::memcpy(&color, source, sizeof color);
        color = (color & keep) | replace;
        std::memcpy(out, &color, sizeof color);
    }
};

} // namespace starlet::gx::detail
