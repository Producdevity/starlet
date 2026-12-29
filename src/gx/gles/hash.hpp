#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace starlet::gx::gl {

inline std::uint64_t hash_words(const std::vector<std::uint32_t>& words) {
    std::uint64_t h = 14695981039346656037ull;
    for (auto w : words) {
        h ^= w;
        h *= 1099511628211ull;
    }
    return h;
}
struct HashLanes {
    std::uint64_t a, b, c, d;
    static std::uint64_t rotate(std::uint64_t x, unsigned r) { return (x << r) | (x >> (64 - r)); }
    HashLanes(const std::uint8_t* p, std::size_t n) {
        constexpr std::uint64_t k = 0x9e3779b97f4a7c15ull;
        a = n;
        b = k;
        c = ~k;
        d = n * k;
        std::size_t i = 0;
        for (; i + 32 <= n; i += 32) {
            std::uint64_t w[4];
            std::memcpy(w, p + i, 32);
            a = rotate(a ^ w[0], 29) * k;
            b = rotate(b ^ w[1], 31) * k;
            c = rotate(c ^ w[2], 27) * k;
            d = rotate(d ^ w[3], 33) * k;
        }
        for (; i < n; ++i) a = rotate(a ^ p[i], 7) * k;
    }
    std::uint64_t low() const {
        return rotate(a, 1) ^ rotate(b, 7) ^ rotate(c, 13) ^ rotate(d, 19) ^ (a * b) ^ (c + d);
    }
    std::uint64_t high() const {
        const auto mix = [](std::uint64_t x) {
            x ^= x >> 32;
            x *= 0xd6e8feb86659fd93ull;
            x ^= x >> 32;
            x *= 0xd6e8feb86659fd93ull;
            return x ^ (x >> 32);
        };
        std::uint64_t high = mix(a);
        high = mix(high ^ b);
        high = mix(high ^ c);
        return mix(high ^ d);
    }
};
// 64 bits suffice, because a collision only matters against the same key's previous content.
inline std::uint64_t hash_bytes(const std::uint8_t* p, std::size_t n) { return HashLanes(p, n).low(); }
inline std::pair<std::uint64_t, std::uint64_t> hash_words_twice(const std::vector<std::uint32_t>& words) {
    std::uint64_t h = 14695981039346656037ull, g = 0xcbf29ce484222325ull ^ 0x517cc1b727220a95ull;
    for (auto w : words) {
        h ^= w;
        h *= 1099511628211ull;
        g = (g ^ w) * 0xbf58476d1ce4e5b9ull;
        g ^= g >> 31;
    }
    return {h, g};
}
}
