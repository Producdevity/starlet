#pragma once

#include "starlet/gx/decoder.hpp"

namespace starlet::gx {

struct ExpandedVertex {
    std::array<float, 3> position{};
    std::array<float, 9> normal{};
    std::array<std::array<std::uint8_t, 4>, 2> colors{};
    std::array<std::array<float, 2>, 8> texcoords{};
    // The rows in use: the vertex's own indices, or the current ones.
    std::array<std::uint8_t, 9> matrix_indices{};
    bool disabled = false;
};

enum class Topology { triangles, lines, points };
enum class VertexError {
    none, invalid_input, invalid_layout, unsupported_layout, invalid_primitive,
    partial_primitive, partially_disabled_primitive, memory_read, storage_limit, read_limit
};

struct VertexLimits {
    std::size_t max_vertices = 65535;
    std::size_t max_indices = 3 * 65535;
    std::size_t max_storage_bytes = 16 * 1024 * 1024;
    std::size_t max_array_bytes = 16 * 1024 * 1024;
};

class VertexSnapshot;
struct VertexResult;
struct VertexCacheLimits { std::size_t bytes = 64 * 1024 * 1024, entries = 4096; };
struct VertexCacheStats { std::uint64_t hits = 0, misses = 0, evictions = 0, invalidations = 0; std::size_t bytes = 0, entries = 0; };
// For one thread. A hit compares the vertex bytes, layout, matrix indices and array bytes read. Draws
// whose arrays have no array_view are not cached. Snapshots can outlive eviction.
class VertexCache {
public:
    explicit VertexCache(VertexCacheLimits = {});
    ~VertexCache();
    VertexCache(const VertexCache&) = delete;
    VertexCache& operator=(const VertexCache&) = delete;
    VertexCacheStats stats() const;
private:
    friend VertexResult capture_vertices(const State&, const Draw&, MemoryReader&, VertexLimits, VertexCache*);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
struct VertexResult {
    VertexError error = VertexError::none;
    std::string message;
    std::shared_ptr<const VertexSnapshot> snapshot;
    explicit operator bool() const { return error == VertexError::none; }
};

class VertexSnapshot {
public:
    const VertexLayout& layout() const { return layout_; }
    const std::vector<ExpandedVertex>& vertices() const { return geometry_->vertices; }
    const std::vector<std::uint16_t>& indices() const { return geometry_->indices; }
    Topology topology() const { return topology_; }
    std::uint8_t primitive() const { return primitive_; }
    std::uint8_t vat() const { return vat_; }
    std::uint64_t state_revision() const { return state_revision_; }
    std::size_t storage_bytes() const { return storage_bytes_; }
    std::size_t array_bytes_read() const { return array_bytes_read_; }

private:
    friend VertexResult capture_vertices(const State&, const Draw&, MemoryReader&, VertexLimits, VertexCache*);
    VertexSnapshot() = default;
    VertexLayout layout_;
    struct Geometry {
        std::vector<ExpandedVertex> vertices;
        std::vector<std::uint16_t> indices;
    };
    std::shared_ptr<const Geometry> geometry_;
    Topology topology_ = Topology::triangles;
    std::uint8_t primitive_ = 0;
    std::uint8_t vat_ = 0;
    std::uint64_t state_revision_ = 0;
    std::size_t storage_bytes_ = 0;
    std::size_t array_bytes_read_ = 0;
};

// Call inside CommandSink::draw; the state and arrays must not change during the call. Absent
// attributes are zero, which is not the hardware's default.
VertexResult capture_vertices(const State& state, const Draw& draw, MemoryReader& memory,
                              VertexLimits limits = {});
VertexResult capture_vertices(const State&, const Draw&, MemoryReader&, VertexLimits, VertexCache*);
// The XF keeps the last vertex's normal, binormal and tangent for later draws without them. Writes those
// of the last enabled vertex and returns the float count: 3, 9, or 0 without a normal or readable array.
unsigned latest_normal(const State&, const Draw&, MemoryReader&, std::array<float, 9>& normal);

// latest_normal in two steps, so a renderer can defer the conversion. capture_normal copies the raw bytes
// now; on 0 it leaves latch as it was. decode_normal writes the first count floats.
struct LatchedNormal {
    Attribute attribute;
    bool byte_dequant = false;
    std::uint8_t count = 0;
    std::array<std::uint8_t, 36> bytes{};
    std::array<bool, 3> native{};
};
unsigned capture_normal(const State&, const Draw&, MemoryReader&, LatchedNormal& latch);
void decode_normal(const LatchedNormal&, std::array<float, 9>& normal);

} // namespace starlet::gx
