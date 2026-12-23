// Reads of the big-endian words and packed fields GX commands and registers hold.
#pragma once

#include <cstdint>
#include <cstring>

namespace starlet::gx {

inline std::uint16_t be16(const std::uint8_t* p) { return static_cast<std::uint16_t>((unsigned{p[0]} << 8) | p[1]); }
inline std::uint32_t be32(const std::uint8_t* p) {
    return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) | (std::uint32_t{p[2]} << 8) | p[3];
}
inline float as_float(std::uint32_t word) {
    float value;
    std::memcpy(&value, &word, sizeof value);
    return value;
}
inline std::int16_t signed11(std::uint32_t value) {
    return static_cast<std::int16_t>(static_cast<int>(value & 1023) - static_cast<int>(value & 1024));
}

} // namespace starlet::gx
