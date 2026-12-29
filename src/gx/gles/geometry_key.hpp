#pragma once

#include "hash.hpp"
#include "starlet/gx/unreported_writes.hpp"
#include "starlet/gx/vertex_stream.hpp"

#include <cstddef>
#include <cstdint>
#include <tuple>
#include <vector>

namespace starlet::gx::gl {

// The state that a display list's conversion depends on, apart from the list and its arrays.
struct GeometryKey {
    std::vector<std::uint32_t> words;
    std::uint64_t hash = 0, hash2 = 0;
    void build(const State& state, const Draw& draw, const StreamFormat& format, bool bases);
};

// One list drawn from several vertex arrays has an entry per array base.
inline void GeometryKey::build(const State& state, const Draw& draw, const StreamFormat& format, bool bases) {
    auto& k = words;
    k.clear();
    k.push_back(draw.primitive | (std::uint32_t{draw.vat} << 8) | (std::uint32_t{draw.vertex_count} << 16));
    // The payload of a merged draw holds the later runs' headers, so the count is part of the key.
    k.push_back(draw.run_count);
    for (unsigned a : {0x50u, 0x60u, 0x70u + draw.vat, 0x80u + draw.vat, 0x90u + draw.vat})
        k.push_back(state.cp(static_cast<std::uint8_t>(a)));
    for (unsigned i = 0; i < 12; ++i) {
        if (bases) k.push_back(state.cp(static_cast<std::uint8_t>(0xa0 + i)));
        k.push_back(state.cp(static_cast<std::uint8_t>(0xb0 + i)) & 255);
    }
    if (format.matrices)
        for (auto w : stream_matrix_latches(state)) k.push_back(w);
    std::tie(hash, hash2) = hash_words_twice(k);
}

struct SourceKey {
    const void* pointer;
    std::uint64_t key;
    std::size_t size;
    bool operator==(const SourceKey& o) const { return pointer == o.pointer && key == o.key && size == o.size; }
};
struct SourceKeyHash {
    std::size_t operator()(const SourceKey& k) const {
        return static_cast<std::size_t>((reinterpret_cast<std::uintptr_t>(k.pointer) * 0x9e3779b97f4a7c15ull) ^ k.key ^
                                        (k.size << 40));
    }
};

// A list changed without a reported write.
inline void note_list(UnreportedWrites& unreported, const Draw& draw) {
    unreported.note(WriteCheck::list, reinterpret_cast<std::uintptr_t>(draw.vertices.data), draw.vertices.size);
}
}
