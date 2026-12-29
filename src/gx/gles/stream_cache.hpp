#pragma once

#include "geometry_draw.hpp"
#include "geometry_key.hpp"
#include "gl_objects.hpp"
#include "projection.hpp"
#include "recording_clock.hpp"
#include "starlet/gx/gles/direct.hpp"
#include "uniforms.hpp"

#include <cstdlib>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace starlet::gx::gl {

// Recording thread. The converted vertices of lists whose arrays change. Only the changed columns are converted again;
// the others stay in GL buffers, in pages.
class StreamCache {
public:
    struct Entry;
    StreamCache(const GlesDirectLimits& limits, const RecordingClock& clock, GlesDirectStats& stats,
                UnreportedWrites& unreported, SegmentObjects& objects)
        : limits_(limits), clock_(clock), stats_(stats), unreported_(unreported), objects_(objects) {}
    // Appends to output and elements, or with retained may return an entry to place() instead.
    StreamResult append(const State& state, const Draw& draw, MemoryReader& memory, const StreamFormat& format,
                        std::vector<std::uint8_t>& output, std::vector<std::uint32_t>& elements, std::uint32_t first,
                        Box* object_bounds = nullptr, Entry** retained = nullptr);
    GeometryDraw place(Entry& entry, const StreamFormat& format);
    // Of the segment being recorded.
    UniformBytes& dynamic_vertices() { return dynamic_vertices_; }
    void end_segment() {
        seal_page();
        trim_pages();
    }
    void clear();
    struct Entry {
        std::size_t bytes = 0;
        std::vector<std::uint32_t> key;
        std::vector<std::uint8_t> fifo;
        std::uint64_t generation = 0;
        StreamGeometry stream;
        std::int32_t page = -1;
        std::uint32_t static_offset = 0, index_offset = 0, payload = 0;
        std::uint64_t dynamic_segment = 0;
        std::uint32_t dynamic_offset = 0;
    };

private:
    struct Page {
        GLuint buffer = 0;
        std::size_t capacity = 0, live = 0;
        std::shared_ptr<std::vector<std::uint8_t>> data;
    };
    void seal_page();
    void release(Entry& entry);
    void trim_pages();
    const GlesDirectLimits& limits_;
    const RecordingClock& clock_;
    GlesDirectStats& stats_;
    UnreportedWrites& unreported_;
    SegmentObjects& objects_;
    GeometryKey key_; // Of the draw being appended.
    std::unordered_map<SourceKey, Entry, SourceKeyHash> entries_;
    std::size_t bytes_ = 0;
    std::vector<Page> pages_;
    std::int32_t open_page_ = -1;
    UniformBytes dynamic_vertices_;
};

// In the header because draws call it.
inline StreamResult StreamCache::append(const State& state, const Draw& draw, MemoryReader& memory,
                                        const StreamFormat& format, std::vector<std::uint8_t>& output,
                                        std::vector<std::uint32_t>& elements, std::uint32_t first, Box* object_bounds,
                                        Entry** retained) {
    const auto identity = memory.source_identity(draw.vertices.data, draw.vertices.size);
    if (!identity.generation || !limits_.geometries)
        return append_stream_vertices(state, draw, memory, format, output, elements, first, nullptr, object_bounds);
    key_.build(state, draw, format, false);
    if (bytes_ > 16 * 1024 * 1024 || entries_.size() >= 4096) {
        for (auto& entry : entries_) release(entry.second);
        entries_.clear();
        bytes_ = 0;
    }
    auto& entry = entries_[{identity.key, key_.hash, draw.vertices.size}];
    if (entry.key != key_.words || ((entry.generation != identity.generation || clock_.frame % 64 == 0) &&
                                    (entry.fifo.size() != draw.vertices.size ||
                                     std::memcmp(entry.fifo.data(), draw.vertices.data, draw.vertices.size)))) {
        if (entry.key == key_.words && entry.generation == identity.generation) note_list(unreported_, draw);
        release(entry);
        bytes_ -= entry.bytes;
        entry = {};
        entry.key = key_.words;
        entry.fifo.assign(draw.vertices.data, draw.vertices.data + draw.vertices.size);
    }
    entry.generation = identity.generation;
    static const bool verify = std::getenv("STARLET_VERIFY_STREAM") != nullptr;
    // The source can change while it is read: a mismatch counts only when conversions before and after agree.
    std::vector<std::uint8_t> before_vertices;
    std::vector<std::uint32_t> before_indices;
    StreamResult before;
    if (verify) before = append_stream_vertices(state, draw, memory, format, before_vertices, before_indices, 0);
    const auto result = entry.stream.update(state, draw, memory, format, &unreported_);
    if (!entry.bytes) {
        entry.bytes = entry.stream.bytes() + entry.fifo.capacity() + entry.key.capacity() * 4 + sizeof(Entry);
        bytes_ += entry.bytes;
    }
    if (!result) return result;
    if (entry.stream.changed_columns()) ++stats_.stream_updates;
    else ++stats_.stream_reuses;
    if (verify) {
        std::vector<std::uint8_t> reference_vertices;
        std::vector<std::uint32_t> reference_indices;
        const auto reference =
            append_stream_vertices(state, draw, memory, format, reference_vertices, reference_indices, 0);
        bool equal = reference && reference_indices.size() == entry.stream.indices().size();
        if (equal)
            for (std::size_t i = 0; i < reference_indices.size(); ++i)
                if (std::memcmp(reference_vertices.data() + std::size_t{reference_indices[i]} * format.stride,
                                entry.stream.vertices().data() + std::size_t{entry.stream.indices()[i]} * format.stride,
                                format.stride)) {
                    equal = false;
                    break;
                }
        const bool memory_stable = before.error == reference.error && before_vertices == reference_vertices &&
                                   before_indices == reference_indices;
        if (!equal && memory_stable && entry.stream.settled())
            throw std::runtime_error("cached stream differs from scalar conversion: " +
                                     entry.stream.describe_sources(state, memory));
        if (equal) ++stats_.stream_verified;
    }
    if (object_bounds) *object_bounds = entry.stream.position_bounds();
    if (retained && result.vertices >= 8 && !format.registers) {
        *retained = &entry;
        return result;
    }
    const auto& converted = entry.stream.vertices();
    output.insert(output.end(), converted.begin(), converted.end());
    for (auto index : entry.stream.indices()) elements.push_back(first + index);
    return result;
}
}
