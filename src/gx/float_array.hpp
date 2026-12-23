#pragma once

#include "starlet/gx/state.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace starlet::gx {

struct FloatBounds {
#if defined(__aarch64__)
    float32x4_t low = vdupq_n_f32(INFINITY), high = vdupq_n_f32(-INFINITY);
    explicit FloatBounds(const std::array<float, 6>* initial = nullptr) {
        if (initial) {
            std::memcpy(&low, initial->data(), 12);
            std::memcpy(&high, initial->data() + 3, 12);
        }
    }
    void extend(const std::uint32_t* xyz) {
        auto values = vdupq_n_f32(0);
        std::memcpy(&values, xyz, 12);
        // Ordered comparisons retain the first zero and ignore NaNs, like std::min and std::max.
        low = vbslq_f32(vcltq_f32(values, low), values, low);
        high = vbslq_f32(vcgtq_f32(values, high), values, high);
    }
    void store(std::array<float, 6>& box) const {
        std::memcpy(box.data(), &low, 12);
        std::memcpy(box.data() + 3, &high, 12);
    }
#else
    std::array<float, 6> bounds{{INFINITY, INFINITY, INFINITY, -INFINITY, -INFINITY, -INFINITY}};
    explicit FloatBounds(const std::array<float, 6>* initial = nullptr) {
        if (initial) bounds = *initial;
    }
    void extend(const std::uint32_t* xyz) {
        float values[3];
        std::memcpy(values, xyz, 12);
        for (unsigned k = 0; k < 3; ++k) {
            bounds[k] = std::min(bounds[k], values[k]);
            bounds[k + 3] = std::max(bounds[k + 3], values[k]);
        }
    }
    void store(std::array<float, 6>& box) const { box = bounds; }
#endif
};

struct FloatArray {
    ByteView bytes;
    std::size_t stride;
    bool native;
    const std::uint8_t* indices;
    std::size_t step, count;

    struct Output {
        std::uint8_t* data;
        std::size_t stride;
        bool track;
        std::size_t first = SIZE_MAX, end = 0;
    };

    // A bounds-only read sees raw position indices. Conversion has already handled disabled vertices.
    template<unsigned IndexBytes, unsigned Components>
    std::size_t gather(std::array<float, 6>* bounds, Output* out = nullptr) const {
        constexpr unsigned size = Components * 4;
        if (bytes.size < size) return 0;
        const auto last = bytes.size - size;
        FloatBounds box(bounds);
        std::size_t i = 0;
        for (; i < count; ++i) {
            const auto* p = indices + i * step;
            const unsigned index = IndexBytes == 1 ? p[0] : unsigned{p[0]} << 8 | p[1];
            if (!out && index == (IndexBytes == 1 ? 255u : 65535u)) break;
            const std::size_t offset = index * stride;
            if (offset > last) break;
            std::uint32_t words[Components];
            std::memcpy(words, bytes.data + offset, size);
            if (!native && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
                for (auto& word : words) word = __builtin_bswap32(word);
            if (Components == 3 && bounds) box.extend(words);
            if (out) {
                std::memcpy(out->data + i * out->stride, words, size);
                if (out->track) {
                    out->first = std::min(out->first, offset);
                    out->end = std::max(out->end, offset + size);
                }
            }
        }
        if (Components == 3 && bounds) box.store(*bounds);
        return i;
    }
};

} // namespace starlet::gx
