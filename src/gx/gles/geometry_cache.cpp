#include "geometry_cache.hpp"
#include "geometry_merge.hpp"
#include "starlet/gx/sync_stats.hpp"
#include "vertex_arrays.hpp"

#include <cstring>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <utility>

namespace starlet::gx::gl {
namespace {
// The GPU then reuses shaded vertices where strips and fans repeat them.
void merge_identical_vertices(std::vector<std::uint8_t>& vertices, std::vector<std::uint32_t>& indices,
                              std::size_t stride) {
    const std::size_t count = vertices.size() / stride;
    if (count < 2) return;
    if (merge_vertex_table(vertices, indices, stride, geometry_record_hash)) return;
    std::vector<std::uint32_t> remap(count);
    std::unordered_multimap<std::uint64_t, std::uint32_t> seen;
    seen.reserve(count);
    std::size_t kept = 0;
    for (std::size_t v = 0; v < count; ++v) {
        const auto* record = vertices.data() + v * stride;
        const auto hash = hash_bytes(record, stride);
        std::uint32_t found = ~0u;
        const auto range = seen.equal_range(hash);
        for (auto it = range.first; it != range.second; ++it)
            if (!std::memcmp(vertices.data() + std::size_t{it->second} * stride, record, stride)) {
                found = it->second;
                break;
            }
        if (found == ~0u) {
            found = static_cast<std::uint32_t>(kept);
            if (kept != v) std::memcpy(vertices.data() + kept * stride, record, stride);
            seen.emplace(hash, found);
            ++kept;
        }
        remap[v] = found;
    }
    if (kept == count) return;
    vertices.resize(kept * stride);
    for (auto& i : indices) i = remap[i];
}
}

bool GeometryCache::sourceless_repeat(std::uint64_t hash) {
    if (source_.generation) return true;
    if (sourceless_pruned_ != clock_.frame) {
        sourceless_pruned_ = clock_.frame;
        for (auto it = sourceless_seen_.begin(); it != sourceless_seen_.end();)
            it = clock_.frame - it->second > 8 ? sourceless_seen_.erase(it) : std::next(it);
    }
    const auto [found, added] = sourceless_seen_.try_emplace(hash, clock_.frame);
    found->second = clock_.frame;
    return !added;
}

void GeometryCache::source_inserted() {
    if (!source_.generation) return;
    if (source_uses_.size() > 4096) source_uses_.clear();
    auto& use = source_uses_[source_.key];
    if (use.inserted && use.inserted < clock_.frame) {
        if (use.reused < reused_frames) {
            if (use.unreused < 255) ++use.unreused;
        } else use.unreused = 0;
        use.reused = 0;
    }
    use.inserted = clock_.frame;
}

// An entry named there before holds older bytes and is now found by hash only.
void GeometryCache::name(Iterator g) {
    g->fifo_generation = source_.generation;
    if (g->fifo_pointer == source_.key) return;
    unname(*g);
    const auto [at, added] = pointers_.try_emplace(SourceKey{source_.key, g->key_hash, g->fifo.size()}, g);
    if (!added) {
        at->second->fifo_pointer = nullptr;
        at->second = g;
    }
    g->fifo_pointer = source_.key;
}

void GeometryCache::unname(Geometry& g) {
    if (!g.fifo_pointer) return;
    pointers_.erase(SourceKey{g.fifo_pointer, g.key_hash, g.fifo.size()});
    g.fifo_pointer = nullptr;
}

// Pending records may still name the entry, so its buffers outlive the segment.
void GeometryCache::erase(Iterator entry) {
    const auto range = index_.equal_range(entry->hash);
    for (auto it = range.first; it != range.second; ++it)
        if (it->second == entry) {
            index_.erase(it);
            break;
        }
    unname(*entry);
    stats_.geometry_bytes -= entry->bytes;
    retired_.splice(retired_.end(), entries_, entry);
}

void GeometryCache::destroy(Geometry& g) {
    if (g.arena < 0) {
        if (g.buffer) {
            objects_.retire_buffer(g.buffer);
            const auto found = std::find(loose_.begin(), loose_.end(), &g);
            if (found != loose_.end()) {
                *found = loose_.back();
                loose_.pop_back();
                loose_bytes_ -= g.payload;
            }
        }
    } else {
        auto& a = arenas_[static_cast<std::size_t>(g.arena)];
        a.live -= g.payload;
        if (!a.live) {
            objects_.retire_buffer(a.buffer);
            a = {};
        }
    }
    g.buffer = 0;
    g.arena = -1;
}

void GeometryCache::pack() {
    std::vector<Geometry*> settled;
    for (auto* g : loose_)
        if (g->inserted < clock_.frame) settled.push_back(g);
    if (settled.size() < 64 && loose_bytes_ < (1u << 20)) return;
    std::stable_sort(settled.begin(), settled.end(), [](const Geometry* a, const Geometry* b) {
        return std::pair(format_key(a->format), a->short_indices) < std::pair(format_key(b->format), b->short_indices);
    });
    // On a stride multiple, so base_vertex addresses them.
    struct Place {
        std::size_t vertices, indices, chunk;
        std::uint32_t vertex_base;
    };
    std::vector<Place> places;
    std::size_t total = 0;
    for (std::size_t begin = 0, end = 0; begin < settled.size(); begin = end) {
        const auto& format = settled[begin]->format;
        const bool narrow = settled[begin]->short_indices;
        std::size_t count = 0;
        for (; end < settled.size() && settled[end]->format == format && settled[end]->short_indices == narrow &&
               (end == begin || count + settled[end]->vertex_count <= (narrow ? 65535u : 0x7fffffffu));
             ++end)
            count += settled[end]->vertex_count;
        const std::size_t stride = format.stride, chunk = (total + stride - 1) / stride * stride;
        total = (chunk + count * stride + 3) & ~std::size_t{3};
        std::uint32_t vertex_base = 0;
        for (auto i = begin; i < end; ++i) {
            places.push_back({chunk + vertex_base * stride, total, chunk, vertex_base});
            vertex_base += settled[i]->vertex_count;
            total += settled[i]->data.size() - settled[i]->index_offset;
        }
    }
    auto packed = std::make_shared<std::vector<std::uint8_t>>(total, 0);
    std::size_t slot = 0;
    while (slot < arenas_.size() && arenas_[slot].buffer) ++slot;
    if (slot == arenas_.size()) arenas_.emplace_back();
    auto& a = arenas_[slot];
    a.buffer = objects_.take(GlKind::buffer);
    a.capacity = total;
    a.live = 0;
    for (std::size_t i = 0; i < settled.size(); ++i) {
        const auto* g = settled[i];
        std::memcpy(packed->data() + places[i].vertices, g->data.data(),
                    std::size_t{g->vertex_count} * g->format.stride);
        const auto rebase = [&](auto index) {
            for (std::size_t at = 0; at < g->data.size() - g->index_offset; at += sizeof index) {
                std::memcpy(&index, g->data.data() + g->index_offset + at, sizeof index);
                index = static_cast<decltype(index)>(index + places[i].vertex_base);
                std::memcpy(packed->data() + places[i].indices + at, &index, sizeof index);
            }
        };
        if (g->short_indices) rebase(std::uint16_t{});
        else rebase(std::uint32_t{});
    }
    objects_.create([buffer = a.buffer, packed] {
        sync_stats::Task timed("seg: geometry arena data");
        glBindVertexArray(0);
        glBindBuffer(GL_ARRAY_BUFFER, buffer);
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(packed->size()), packed->data(), GL_STATIC_DRAW);
    });
    for (std::size_t i = 0; i < settled.size(); ++i) {
        auto* g = settled[i];
        objects_.retire_buffer(g->buffer);
        g->buffer = a.buffer;
        g->arena = static_cast<std::int32_t>(slot);
        g->base_vertex = static_cast<std::int32_t>(places[i].chunk / g->format.stride);
        g->vertex_base = places[i].vertex_base;
        g->index_offset = static_cast<std::uint32_t>(places[i].indices);
        a.live += g->payload;
        loose_bytes_ -= g->payload;
        stats_.geometry_bytes -= g->data.size();
        g->bytes -= g->data.size();
        std::vector<std::uint8_t>().swap(g->data);
    }
    loose_.erase(std::remove_if(loose_.begin(), loose_.end(), [](const Geometry* g) { return g->arena >= 0; }),
                 loose_.end());
    release_sparse_arena();
}

// Arenas shrink only when empty, so the sparsest one is emptied once dead space dominates.
void GeometryCache::release_sparse_arena() {
    std::size_t capacity = 0, live = 0, sparsest = arenas_.size();
    for (std::size_t i = 0; i < arenas_.size(); ++i)
        if (arenas_[i].buffer) {
            capacity += arenas_[i].capacity;
            live += arenas_[i].live;
            if (sparsest == arenas_.size() ||
                arenas_[i].live * arenas_[sparsest].capacity < arenas_[sparsest].live * arenas_[i].capacity)
                sparsest = i;
        }
    if (sparsest == arenas_.size() || capacity < (8u << 20) || capacity < 2 * live) return;
    for (auto it = entries_.begin(); it != entries_.end();) {
        const auto next = std::next(it);
        if (it->arena == static_cast<std::int32_t>(sparsest) && it->segment != clock_.segment) erase(it);
        it = next;
    }
}

Geometry* GeometryCache::insert(const State& state, const Draw& draw, MemoryReader& memory, std::uint64_t hash,
                                const StreamFormat& format) {
    vertices_.clear();
    indices_.clear();
    result_ = append_stream_vertices(state, draw, memory, format, vertices_, indices_, 0, &spans_);
    if (!result_) throw std::runtime_error(result_.message);
    if (!result_.indices) return nullptr;
    if (!spans_.viewed) return nullptr;
    Geometry g;
    g.hash = hash;
    g.hash2 = hash2_;
    g.key = key_.words;
    g.key_hash = key_.hash;
    g.key_hash2 = key_.hash2;
    g.format = format;
    g.fifo.assign(draw.vertices.data, draw.vertices.data + draw.vertices.size);
    g.vertex_count = result_.vertices;
    g.index_count = result_.indices;
    for (unsigned a = 0; a < 12; ++a) {
        const auto& s = spans_.arrays[a];
        if (s.first == s.end) continue;
        const auto base = state.cp(static_cast<std::uint8_t>(0xa0 + a));
        // Source memory is stable for the whole draw callback.
        const auto view = memory.array_view(base);
        if (!view.bytes.data || !same_encoding(view, s.native_unit, s.host_order) || s.end > view.bytes.size)
            return nullptr;
        const auto generation = memory.range_generation(view, base + s.first, s.end - s.first);
        g.spans.push_back({a, base, s.first, s.end, s.native_unit, s.host_order,
                           std::vector<std::uint8_t>(view.bytes.data + s.first, view.bytes.data + s.end), generation});
        g.volatile_data |= !generation || volatile_bases_.count(base) != 0;
    }
    g.phase = static_cast<std::uint8_t>(hash & full_check_mask);
    merge_identical_vertices(vertices_, indices_, format.stride);
    g.vertex_count = static_cast<std::uint32_t>(vertices_.size() / format.stride);
    if (!format.matrices) {
        g.box = bounds(vertices_.data(), g.vertex_count, format.stride);
        g.boxed = true;
        constexpr std::uint32_t cluster_indices = 3 * 256;
        if (g.index_count >= 4 * cluster_indices) {
            for (std::uint32_t first = 0; first < g.index_count; first += cluster_indices) {
                const auto count = std::min(cluster_indices, g.index_count - first);
                Box box{{INFINITY, INFINITY, INFINITY, -INFINITY, -INFINITY, -INFINITY}};
                std::uint32_t low = ~0u, high = 0;
                for (std::uint32_t i = first; i < first + count; ++i) {
                    float position[3];
                    std::memcpy(position, vertices_.data() + std::size_t{indices_[i]} * format.stride, sizeof position);
                    for (unsigned k = 0; k < 3; ++k) {
                        box[k] = std::min(box[k], position[k]);
                        box[3 + k] = std::max(box[3 + k], position[k]);
                    }
                    low = std::min(low, indices_[i]);
                    high = std::max(high, indices_[i]);
                }
                g.clusters.push_back({first, count, box, low, high});
            }
        }
    }
    std::size_t span_bytes = 0;
    for (const auto& span : g.spans) span_bytes += span.bytes.size();
    g.short_indices = g.vertex_count <= 65536;
    const auto index_bytes = std::size_t{g.index_count} * (g.short_indices ? 2 : 4);
    g.bytes = sizeof(Geometry) + g.fifo.size() + vertices_.size() + index_bytes + g.key.size() * 4 +
              g.spans.size() * sizeof(Geometry::Span) + span_bytes;
    if (g.bytes > limits_.geometry_bytes) return nullptr;
    const auto vertex_bytes = (vertices_.size() + 15) & ~std::size_t{15};
    g.data.assign(vertex_bytes + index_bytes, 0);
    std::memcpy(g.data.data(), vertices_.data(), vertices_.size());
    if (g.short_indices)
        for (std::size_t i = 0; i < indices_.size(); ++i) {
            const auto narrow = static_cast<std::uint16_t>(indices_[i]);
            std::memcpy(g.data.data() + vertex_bytes + i * 2, &narrow, 2);
        }
    else std::memcpy(g.data.data() + vertex_bytes, indices_.data(), index_bytes);
    g.payload = static_cast<std::uint32_t>(g.data.size());
    g.index_offset = static_cast<std::uint32_t>(vertex_bytes);
    g.bytes += g.data.size(); // The CPU copy, until packed.
    g.buffer = objects_.take(GlKind::buffer);
    objects_.create([buffer = g.buffer, data = g.data] {
        sync_stats::Task timed("seg: geometry data");
        glBindVertexArray(0);
        glBindBuffer(GL_ARRAY_BUFFER, buffer);
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(data.size()), data.data(), GL_STATIC_DRAW);
    });
    g.inserted = clock_.frame;
    g.segment = clock_.segment;
    entries_.push_front(std::move(g));
    index_.emplace(hash, entries_.begin());
    stats_.geometry_bytes += entries_.front().bytes;
    ++stats_.geometry_misses;
    loose_.push_back(&entries_.front());
    loose_bytes_ += entries_.front().payload;
    if (source_.generation) name(entries_.begin());
    source_inserted();
    evict();
    return &entries_.front();
}

void GeometryCache::evict() {
    while (entries_.size() > limits_.geometries || stats_.geometry_bytes > limits_.geometry_bytes) {
        const auto last = std::prev(entries_.end());
        if (last->segment == clock_.segment) return; // Pending records still name it.
        erase(last);
    }
}

void GeometryCache::release_retired() {
    for (auto& g : retired_) destroy(g);
    retired_.clear();
}

void GeometryCache::clear() {
    for (auto& g : entries_) destroy(g);
    for (auto& g : retired_) destroy(g);
}

void GeometryCache::destroy_arenas() {
    for (const auto& a : arenas_)
        if (a.buffer) glDeleteBuffers(1, &a.buffer);
}
}
