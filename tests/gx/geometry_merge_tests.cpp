#include "../../src/gx/gles/geometry_merge.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>

using namespace starlet::gx::gl;
namespace {
using Vertices = std::vector<std::uint8_t>;
using Indices = std::vector<std::uint32_t>;
std::uint32_t seed = 0x51fcd129;
std::uint32_t next() {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

// Independent first-occurrence reference, intentionally ignores the hash table layout.
void reference(Vertices& vertices, Indices& indices, std::size_t stride) {
    const auto count = vertices.size() / stride;
    Vertices unique;
    Indices remap(count);
    for (std::size_t v = 0; v < count; ++v) {
        const auto* bytes = vertices.data() + v * stride;
        std::size_t found = 0;
        for (; found < unique.size() / stride; ++found)
            if (!std::memcmp(unique.data() + found * stride, bytes, stride)) break;
        if (found == unique.size() / stride) unique.insert(unique.end(), bytes, bytes + stride);
        remap[v] = static_cast<std::uint32_t>(found);
    }
    vertices.swap(unique);
    for (auto& i : indices) i = remap[i];
}
}
int main() {
    unsigned cases = 0;
    for (unsigned stride : {1u, 3u, 4u, 12u, 16u, 24u, 32u, 44u, 73u, 121u})
        for (unsigned count : {1u, 2u, 3u, 8u, 17u, 32u, 65u, 127u, 256u, 511u})
            for (unsigned rep = 0; rep < 8; ++rep) {
                Vertices vertices(std::size_t{count} * stride);
                Indices indices(count * 2);
                const unsigned unique = 1 + next() % count;
                for (unsigned i = 0; i < count; ++i)
                    if (i < unique)
                        for (unsigned j = 0; j < stride; ++j)
                            vertices[std::size_t{i} * stride + j] = std::uint8_t(next());
                    else
                        std::memcpy(vertices.data() + std::size_t{i} * stride,
                                    vertices.data() + std::size_t{next() % unique} * stride, stride);
                for (auto& i : indices) i = next() % count;
                auto expected = vertices;
                auto expected_indices = indices;
                reference(expected, expected_indices, stride);
                for (bool collisions : {false, true}) {
                    auto actual = vertices;
                    auto actual_indices = indices;
                    const auto hash = [collisions](const std::uint8_t* bytes, std::size_t size) {
                        return collisions ? std::uint64_t{0} : geometry_record_hash(bytes, size);
                    };
                    if (!merge_vertex_table(actual, actual_indices, stride, hash) || actual != expected ||
                        actual_indices != expected_indices)
                        return 1;
                    ++cases;
                }
            }
    std::cout << cases << " exact geometry remaps passed, including complete hash collisions\n";
}
