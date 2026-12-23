// Reads of the words and packed fields GX commands and registers hold.
#pragma once

#include "../bytes.hpp"

#include <cstdint>
#include <cstring>

namespace starlet::gx {

inline float as_float(std::uint32_t word) {
    float value;
    std::memcpy(&value, &word, sizeof value);
    return value;
}
inline std::int16_t signed11(std::uint32_t value) {
    return static_cast<std::int16_t>(static_cast<int>(value & 1023) - static_cast<int>(value & 1024));
}

} // namespace starlet::gx
