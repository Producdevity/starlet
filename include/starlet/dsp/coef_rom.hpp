#pragma once

#include <cstdint>

namespace starlet::dsp {

// Data memory 0x1000-0x17FF of Dolphin's free DSP ROM: three 4-tap polyphase resampling tables of 0x200 words,
// then zeros except for a few words that the GBA microcode needs.
constexpr std::uint32_t kCoefRomWords = 0x800;
const std::int16_t* coef_rom();

} // namespace starlet::dsp
