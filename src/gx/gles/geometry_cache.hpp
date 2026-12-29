#pragma once

#include "array_views.hpp"
#include "geometry_key.hpp"
#include "gl_objects.hpp"
#include "hash.hpp"
#include "projection.hpp"
#include "recording_clock.hpp"
#include "starlet/gx/gles/direct.hpp"

#include <algorithm>
#include <cstring>
#include <list>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace starlet::gx::gl {

struct Geometry {
    // First, because every hit reads them.
    std::uint64_t hash = 0, key_hash = 0, key_hash2 = 0;
    std::uint64_t validated_epoch = 0;
    std::uint64_t segment = 0, inserted = 0;
    // Set while the cache finds this entry by pointer.
    const void* fifo_pointer = nullptr; // MemoryReader::source_identity.
    std::uint64_t fifo_generation = 0;
    GLuint buffer = 0;
    std::int32_t arena = -1, base_vertex = 0;
    std::uint32_t vertex_count = 0, index_count = 0;
    std::uint32_t index_offset = 0, payload = 0;
    std::uint32_t vertex_base = 0; // From base_vertex; the packed indices include it.
    StreamFormat format;
    bool short_indices = false;
    // A source changed without a reported write: compared in full every frame.
    bool volatile_data = false;
    std::uint8_t phase = 0; // Of the entry's periodic full comparison.
    bool kept = false;      // Enough later frames drew it (source_hit).
    // Of single-matrix geometry in object space.
    bool boxed = false;
    Box box{};
    struct Span {
        unsigned array;
        std::uint32_t base;
        std::size_t first, end;
        std::uint8_t native_unit;
        bool host_order;
        std::vector<std::uint8_t> bytes;
        std::uint64_t generation;
    };
    std::vector<Span> spans;
    std::uint64_t hash2 = 0;
    std::vector<std::uint32_t> key;
    std::vector<std::uint8_t> fifo;
    // Loose entries own buffer and keep data for packing; packed ones live in an arena.
    std::vector<std::uint8_t> data;
    std::size_t bytes = 0;
    // Indices [first, first + count) reference vertices [low, high]. Runs outside the clip volume are not drawn.
    struct Cluster {
        std::uint32_t first, count;
        Box box;
        std::uint32_t low, high;
    };
    std::vector<Cluster> clusters;
};

// Recording thread. Converted display lists in GL buffers, reused while the list and the arrays it reads keep their
// bytes.
class GeometryCache {
public:
    struct Lookup {
        Geometry* entry = nullptr;
        bool cache = false; // Without an entry: insert() one.
        std::uint64_t hash = 0;
    };
    GeometryCache(const GlesDirectLimits& limits, const RecordingClock& clock, GlesDirectStats& stats,
                  UnreportedWrites& unreported, SegmentObjects& objects, ArrayViews& views)
        : limits_(limits), clock_(clock), stats_(stats), unreported_(unreported), objects_(objects), views_(views) {}
    bool cacheable(const Draw& draw) const;
    [[gnu::always_inline]] Lookup find(const State& state, const Draw& draw, MemoryReader& memory,
                                       const StreamFormat& format) {
        key_.build(state, draw, format, true);
        Lookup found;
        found.entry = find_by_pointer(draw, memory);
        found.cache = found.entry || (!unreused_source() && !unstable(found.hash = hash_of(draw)));
        if (found.cache && !found.entry) found.entry = find_by_hash(draw, memory, found.hash);
        if (found.cache && !found.entry && !sourceless_repeat(found.hash)) found.cache = false;
        if (found.entry) source_hit(*found.entry);
        return found;
    }
    // Converts the draw of the last find(). Null when it cannot be cached; the draw is then in converted(), vertices()
    // and indices().
    Geometry* insert(const State& state, const Draw& draw, MemoryReader& memory, std::uint64_t hash,
                     const StreamFormat& format);
    const StreamResult& converted() const { return result_; }
    const std::vector<std::uint8_t>& vertices() const { return vertices_; }
    const std::vector<std::uint32_t>& indices() const { return indices_; }
    std::size_t size() const { return entries_.size(); }
    // Moves the entries of earlier frames into an arena, once there are enough.
    void pack();
    // Once the segment's records are handed over.
    void release_retired();
    void evict();
    void clear();
    // GL thread, once recording has ended.
    void destroy_arenas();

private:
    using Iterator = std::list<Geometry>::iterator;
    // Mali pays per draw for every live buffer, and copies a whole buffer written while submitted draws use it, so an
    // arena is written once, before its first draw. Entries of one format are adjacent and share a base vertex, so
    // draws can merge.
    struct Arena {
        GLuint buffer = 0;
        std::size_t capacity = 0, live = 0;
    };
    // Entries that later frames do not reuse are streamed, such as lists over arrays the CPU rewrites at another
    // address every frame. reused counts the later frames that drew the newest entry.
    struct SourceUse {
        std::uint64_t inserted = 0, hit = 0;
        std::uint8_t reused = 0, unreused = 0;
    };
    static constexpr unsigned reused_frames = 4;
    // Every 64th frame, staggered per entry, sources reported unchanged are still compared, to catch unreported writes.
    static constexpr unsigned full_check_mask = 63;
    // A GL buffer costs more than streaming a few draws. Tried again after 64 frames, doubling up to 2048.
    bool unreused_source() const {
        if (!source_.generation) return false;
        const auto found = source_uses_.find(source_.key);
        if (found == source_uses_.end() || found->second.unreused < 2) return false;
        return clock_.frame - found->second.inserted < (64u << std::min(found->second.unreused - 2, 5));
    }
    bool unstable(std::uint64_t hash) const {
        const auto found = unstable_.find(hash);
        return found != unstable_.end() && found->second >= 2;
    }
    void source_hit(Geometry& entry) {
        if (entry.kept || !source_.generation) return;
        const auto found = source_uses_.find(source_.key);
        if (found == source_uses_.end()) return;
        auto& use = found->second;
        if (entry.inserted != use.inserted || use.hit == clock_.frame || use.inserted == clock_.frame) return;
        use.hit = clock_.frame;
        entry.kept = ++use.reused >= reused_frames;
    }
    std::uint64_t hash_of(const Draw& draw) {
        const HashLanes lanes(draw.vertices.data, draw.vertices.size);
        hash2_ = lanes.high() ^ (key_.hash2 * 0x9e3779b97f4a7c15ull);
        return lanes.low() ^ (key_.hash * 0x9e3779b97f4a7c15ull);
    }
    Geometry* find_by_pointer(const Draw& draw, MemoryReader& memory);
    Geometry* find_by_hash(const Draw& draw, MemoryReader& memory, std::uint64_t hash);
    Geometry* validate(Iterator entry, MemoryReader& memory);
    static bool same_encoding(const MemoryArrayView& view, std::uint8_t native_unit, bool host_order) {
        return view.host_order == host_order && (host_order || view.native_unit == native_unit);
    }
    bool span_valid(Geometry::Span& span, MemoryReader& memory, bool full);
    bool sourceless_repeat(std::uint64_t hash);
    void source_inserted();
    void name(Iterator g);
    void unname(Geometry& g);
    void erase(Iterator entry);
    void destroy(Geometry& g);
    void release_sparse_arena();
    const GlesDirectLimits& limits_;
    const RecordingClock& clock_;
    GlesDirectStats& stats_;
    UnreportedWrites& unreported_;
    SegmentObjects& objects_;
    ArrayViews& views_;
    std::list<Geometry> entries_, retired_;
    std::unordered_multimap<std::uint64_t, Iterator> index_;
    // One list drawn from several vertex arrays has an entry per array base.
    std::unordered_map<SourceKey, Iterator, SourceKeyHash> pointers_;
    std::vector<Arena> arenas_;
    std::vector<Geometry*> loose_;
    std::size_t loose_bytes_ = 0;
    // Their sources changed after caching, so they are streamed.
    std::unordered_map<std::uint64_t, std::uint8_t> unstable_;
    std::unordered_set<std::uint32_t> volatile_bases_;
    std::unordered_map<const void*, SourceUse> source_uses_;
    // Payloads without a source identity, by content hash and the frame last seen. Cached once their content repeats.
    std::unordered_map<std::uint64_t, std::uint64_t> sourceless_seen_;
    std::uint64_t sourceless_pruned_ = 0;
    // Of the last draw looked up.
    MemoryReader::SourceIdentity source_;
    GeometryKey key_;
    std::uint64_t hash2_ = 0;
    StreamArraySpans spans_;
    StreamResult result_;
    std::vector<std::uint8_t> vertices_;
    std::vector<std::uint32_t> indices_;
};

// In the header because draws call them.
inline bool GeometryCache::cacheable(const Draw& draw) const {
    if (draw.total_vertices() < std::max(3u, limits_.geometry_min_vertices)) return false;
    const auto& l = draw.layout;
    auto indexed = [](const Attribute& a) {
        return a.mode == AttributeMode::index8 || a.mode == AttributeMode::index16;
    };
    if (indexed(l.position) || indexed(l.normal)) return true;
    for (const auto& a : l.colors)
        if (indexed(a)) return true;
    for (const auto& a : l.texcoords)
        if (indexed(a)) return true;
    return false;
}

// full compares the bytes even at an unchanged write generation.
inline bool GeometryCache::span_valid(Geometry::Span& span, MemoryReader& memory, bool full) {
    const auto view = views_.of(memory, span.base);
    if (!view.bytes.data || !same_encoding(view, span.native_unit, span.host_order) || span.end > view.bytes.size)
        return false;
    const auto generation = memory.range_generation(view, span.base + span.first, span.end - span.first);
    if (!full && generation && generation == span.generation) return true;
    stats_.geometry_validated_bytes += span.end - span.first;
    if (std::memcmp(view.bytes.data + span.first, span.bytes.data(), span.bytes.size())) {
        if (generation == span.generation) {
            volatile_bases_.insert(span.base);
            if (generation) unreported_.note(WriteCheck::array, span.base + span.first, span.end - span.first);
        }
        return false;
    }
    span.generation = generation;
    return true;
}

inline Geometry* GeometryCache::find_by_pointer(const Draw& draw, MemoryReader& memory) {
    source_ = memory.source_identity(draw.vertices.data, draw.vertices.size);
    if (!source_.generation) return nullptr;
    const auto found = pointers_.find({source_.key, key_.hash, draw.vertices.size});
    if (found == pointers_.end()) return nullptr;
    const auto entry = found->second;
    if (entry->fifo_generation != source_.generation || entry->key_hash2 != key_.hash2) return nullptr;
    if (((clock_.frame + entry->phase) & full_check_mask) == 0) {
        if (entry->key != key_.words) return nullptr;
        if (std::memcmp(entry->fifo.data(), draw.vertices.data, draw.vertices.size)) {
            note_list(unreported_, draw);
            return nullptr;
        }
    }
    return validate(entry, memory);
}

inline Geometry* GeometryCache::validate(Iterator entry, MemoryReader& memory) {
    bool valid = true;
    const bool full = entry->volatile_data || ((clock_.frame + entry->phase) & full_check_mask) == 0;
    const auto epoch = full ? 0 : memory.write_epoch();
    if (!epoch || entry->validated_epoch != epoch) {
        for (auto& span : entry->spans)
            if (!span_valid(span, memory, full)) {
                valid = false;
                break;
            }
        // After the checks, because reading an array may advance the epoch.
        entry->validated_epoch = valid && !full ? memory.write_epoch() : 0;
    }
    if (!valid) {
        if (unstable_.size() > 4096) unstable_.clear();
        auto& changes = unstable_[entry->hash];
        if (changes < 255) ++changes;
        erase(entry);
        return nullptr;
    }
    entries_.splice(entries_.begin(), entries_, entry);
    entry->segment = clock_.segment;
    ++stats_.geometry_hits;
    return &*entry;
}

inline Geometry* GeometryCache::find_by_hash(const Draw& draw, MemoryReader& memory, std::uint64_t hash) {
    const auto range = index_.equal_range(hash);
    for (auto it = range.first; it != range.second; ++it) {
        const auto entry = it->second;
        if (entry->hash2 != hash2_ || entry->key_hash != key_.hash || entry->fifo.size() != draw.vertices.size)
            continue;
        // The key is two 64-bit hashes and the size; the bytes are compared once per period.
        if (((clock_.frame + entry->phase) & full_check_mask) == 0 &&
            (entry->key != key_.words || std::memcmp(entry->fifo.data(), draw.vertices.data, draw.vertices.size))) {
            erase(entry);
            return nullptr;
        }
        const auto found = validate(entry, memory);
        if (found && source_.generation) name(entry);
        return found;
    }
    return nullptr;
}
}
