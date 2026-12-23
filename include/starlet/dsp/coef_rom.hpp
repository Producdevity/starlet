#pragma once

#include <cstdint>

namespace starlet::dsp {

// The coefficients of Dolphin's free DSP ROM (data memory 0x1000-0x17FF): three 4-tap polyphase
// resampling tables of 0x200 words, then zeros but for a few words the GBA microcode needs.
constexpr std::uint32_t kCoefRomWords = 0x800;
const std::int16_t* coef_rom();

} // namespace starlet::dsp
