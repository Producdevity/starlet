#pragma once
#if defined(__aarch64__)
#include <arm_neon.h>
#include <cstdint>
#include <algorithm>

namespace starlet::dsp::ax_detail {

// AX holds its signed 24-bit bus samples as interleaved upper/lower words.
// Process the same 32 samples as the DSP ROM, with no changes to the mixer state.
template <bool Ramp>
inline std::uint16_t mix_arm(std::uint16_t* bus, const std::uint16_t* input,
                             const std::uint16_t* volumes, std::uint16_t scalar_volume) {
    int32x4_t last;
    for (int i = 0; i < 32; i += 8) {
        const auto samples = vreinterpretq_s16_u16(vld1q_u16(input + i));
        const auto vols = Ramp ? vld1q_u16(volumes + i) : vdupq_n_u16(scalar_volume);
        const auto before = vld2q_u16(bus + 2 * i);
        const auto mix_four = [](int16x4_t x, uint16x4_t v, uint16x4_t hi, uint16x4_t lo,
                                 int32x4_t& product) {
            product = vshrq_n_s32(vmulq_s32(vmovl_s16(x), vreinterpretq_s32_u32(vmovl_u16(v))), 15);
            const auto b = vorrq_u32(vshll_n_u16(hi, 16), vmovl_u16(lo));
            const auto sum = vaddq_u32(b, vreinterpretq_u32_s32(product));
            const auto high = vshrq_n_s32(vreinterpretq_s32_u32(vshlq_n_u32(sum, 8)), 24);
            return uint16x4x2_t{{vreinterpret_u16_s16(vmovn_s32(high)), vmovn_u32(sum)}};
        };
        int32x4_t unused;
        const auto l = mix_four(vget_low_s16(samples), vget_low_u16(vols),
                                vget_low_u16(before.val[0]), vget_low_u16(before.val[1]), unused);
        const auto h = mix_four(vget_high_s16(samples), vget_high_u16(vols),
                                vget_high_u16(before.val[0]), vget_high_u16(before.val[1]), last);
        const uint16x8x2_t after{{vcombine_u16(l.val[0], h.val[0]), vcombine_u16(l.val[1], h.val[1])}};
        vst2q_u16(bus + 2 * i, after);
    }
    return static_cast<std::uint16_t>(std::clamp(vgetq_lane_s32(last, 3), -32768, 32767));
}

// Saturating doubling high signed multiply matches AX's 40-bit middle-word read,
// including the single saturated corner case -32768 * -32768.
inline void volume_arm(std::uint16_t* samples, std::uint16_t* scratch,
                       std::uint16_t start, std::uint16_t step) {
    constexpr std::uint16_t indices[] = {0, 1, 2, 3, 4, 5, 6, 7};
    auto ramp = vaddq_u16(vdupq_n_u16(start), vmulq_n_u16(vld1q_u16(indices), step));
    const auto advance = vdupq_n_u16(static_cast<std::uint16_t>(step * 8u));
    for (int i = 0; i < 32; i += 8) {
        vst1q_u16(scratch + i, ramp);
        const auto in = vreinterpretq_s16_u16(vld1q_u16(samples + i));
        const auto out = vqdmulhq_s16(in, vreinterpretq_s16_u16(ramp));
        vst1q_u16(samples + i, vreinterpretq_u16_s16(out));
        ramp = vaddq_u16(ramp, advance);
    }
}

} // namespace starlet::dsp::ax_detail
#endif
