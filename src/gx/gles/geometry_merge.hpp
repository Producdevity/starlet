#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

namespace starlet::gx::gl {

// A short record hash; equality is always checked against the complete vertex bytes.
inline std::uint64_t geometry_record_hash(const std::uint8_t* data, std::size_t size) {
    constexpr std::uint64_t prime = 0x9e3779b97f4a7c15ull;
    std::uint64_t hash = std::uint64_t{size} * prime;
    while (size >= 8) {
        std::uint64_t word;
        std::memcpy(&word, data, 8);
        hash = (hash ^ word) * prime;
        hash = (hash << 27) | (hash >> 37);
        data += 8;
        size -= 8;
    }
    std::uint64_t tail = 0;
    if (size) std::memcpy(&tail, data, size);
    hash = (hash ^ tail) * prime;
    hash ^= hash >> 30;
    hash *= 0xbf58476d1ce4e5b9ull;
    hash ^= hash >> 27;
    hash *= 0x94d049bb133111ebull;
    return hash ^ (hash >> 31);
}

// A contiguous table avoids allocating and following one node per vertex. The
// first byte-identical occurrence always keeps its original order and index.
// The hash parameter also lets tests force full collisions.
template <class Hash> bool merge_vertex_table(std::vector<std::uint8_t>& vertices,
                                              std::vector<std::uint32_t>& indices, std::size_t stride, Hash hash) {
    if (!stride) return false;
    const auto count = vertices.size() / stride;
    if (count < 2) return true;
    if (count > 0x7fffffffu || count > std::numeric_limits<std::size_t>::max() / 2) return false;
    struct Slot { std::uint64_t hash = 0; std::uint32_t index = ~0u; };
    std::size_t capacity = 1;
    while (capacity < count * 2) {
        if (capacity > std::numeric_limits<std::size_t>::max() / 2) return false;
        capacity *= 2;
    }
    if (capacity > std::vector<Slot>().max_size()) return false;
    std::vector<Slot> slots(capacity);
    std::vector<std::uint32_t> remap(count);
    const auto mask = capacity - 1;
    std::size_t kept = 0;
    for (std::size_t v = 0; v < count; ++v) {
        const auto* record = vertices.data() + v * stride;
        const auto key = hash(record, stride);
        auto at = std::size_t(key) & mask;
        std::uint32_t found;
        for (;;) {
            auto& slot = slots[at];
            if (slot.index == ~0u) {
                found = static_cast<std::uint32_t>(kept);
                if (kept != v) std::memcpy(vertices.data() + kept * stride, record, stride);
                slot.hash = key;
                slot.index = found;
                ++kept;
                break;
            }
            if (slot.hash == key && !std::memcmp(vertices.data() + std::size_t{slot.index} * stride, record, stride)) {
                found = slot.index;
                break;
            }
            at = (at + 1) & mask;
        }
        remap[v] = found;
    }
    if (kept != count) {
        vertices.resize(kept * stride);
        for (auto& i : indices) i = remap[i];
    }
    return true;
}
}
