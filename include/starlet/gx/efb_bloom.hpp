#pragma once

#include <array>
#include <cstdint>

namespace starlet::gx {

// Super Mario Galaxy's bloom (BloomEffect::postDraw): a 4x4 downsample masked by luminance, a 12-tap blur
// at 160x114 and a 36-tap blur of that at 80x57, both scaled by intensity and added to the scene.
struct EfbBloom {
    std::uint8_t threshold = 128; // Luminance a downsampled texel must exceed.
    std::uint8_t level1_weight = 0, level2_weight = 0; // Per tap, 0..255.
    std::uint8_t intensity = 0;
    // Texture coordinate offsets of the taps; t grows downwards.
    std::array<std::array<float, 2>, 12> level1{};
    std::array<std::array<float, 2>, 36> level2{};
};

// begin_bloom sets the EFB colour aside and clears it to opaque black, keeping depth. end_bloom adds the
// bloom of what was drawn since to that scene and puts it back. Calls come in pairs.
class EfbBloomBackend {
public:
    virtual ~EfbBloomBackend() = default;
    virtual void begin_bloom() = 0;
    virtual void end_bloom(const EfbBloom&) = 0;
};

} // namespace starlet::gx
