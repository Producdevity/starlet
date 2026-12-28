#pragma once

#include <cstddef>
#include <cstdint>

// Stands in for xxhash, which Aurora brings along.
inline std::uint64_t XXH3_64bits(const void* data, std::size_t size) {
    std::uint64_t hash = size;
    for (std::size_t i = 0; i < size; ++i) hash = (hash ^ static_cast<const std::uint8_t*>(data)[i]) * 0x100000001b3ull;
    return hash;
}
