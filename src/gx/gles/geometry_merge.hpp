#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace starlet::gx::gl {

struct MergeSlot {
    static constexpr std::uint32_t empty = ~0u;
    std::uint64_t hash = 0;
    std::uint32_t vertex = empty;
};

// Mixed first: the low bits of hash_bytes hardly differ between 32-byte vertices on a grid.
inline std::size_t first_slot(std::uint64_t hash, std::size_t capacity) {
    hash ^= hash >> 32;
    hash *= 0x9e3779b97f4a7c15ull;
    hash ^= hash >> 32;
    return hash & (capacity - 1);
}

// Keeps the first of identical vertices, so the GPU reuses shaded ones where strips and fans repeat them.
template <class Hash>
void merge_identical_vertices(std::vector<std::uint8_t>& vertices, std::vector<std::uint32_t>& indices,
                              std::size_t stride, Hash hash) {
    const std::size_t count = vertices.size() / stride;
    if (count < 2) return;
    std::size_t capacity = 4;
    while (capacity < count * 2) capacity *= 2;
    std::vector<MergeSlot> slots(capacity);
    std::vector<std::uint32_t> remap(count);
    std::size_t kept = 0;
    for (std::size_t v = 0; v < count; ++v) {
        const auto* record = vertices.data() + v * stride;
        const auto key = hash(record, stride);
        const auto same = [&](const MergeSlot& slot) {
            return slot.hash == key &&
                   !std::memcmp(vertices.data() + std::size_t{slot.vertex} * stride, record, stride);
        };
        std::size_t at = first_slot(key, capacity);
        while (slots[at].vertex != MergeSlot::empty && !same(slots[at])) at = (at + 1) & (capacity - 1);
        if (slots[at].vertex == MergeSlot::empty) {
            slots[at] = {key, static_cast<std::uint32_t>(kept)};
            if (kept != v) std::memcpy(vertices.data() + kept * stride, record, stride);
            ++kept;
        }
        remap[v] = slots[at].vertex;
    }
    if (kept == count) return;
    vertices.resize(kept * stride);
    for (auto& i : indices) i = remap[i];
}
}
