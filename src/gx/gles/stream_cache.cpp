#include "stream_cache.hpp"
#include "starlet/gx/sync_stats.hpp"

#include <algorithm>
#include <cstring>

namespace starlet::gx::gl {
namespace {
// Mali-G31 r20p0 fetches wrong attributes for some draws whose split vertex bindings start off this boundary.
constexpr std::size_t binding_alignment = 64;
std::size_t align_binding(std::size_t offset) { return (offset + binding_alignment - 1) & ~(binding_alignment - 1); }
}

void StreamCache::seal_page() {
    if (open_page_ < 0) return;
    auto& page = pages_[open_page_];
    objects_.create([buffer = page.buffer, data = std::move(page.data)] {
        sync_stats::Task timed("seg: stream page data");
        glBindVertexArray(0);
        glBindBuffer(GL_ARRAY_BUFFER, buffer);
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(data->size()), data->data(), GL_STATIC_DRAW);
    });
    open_page_ = -1;
}

void StreamCache::release(Entry& entry) {
    if (entry.page < 0) return;
    auto& page = pages_[entry.page];
    page.live -= entry.payload;
    if (!page.live) {
        if (open_page_ == entry.page) seal_page();
        objects_.retire_buffer(page.buffer);
        page = {};
    }
    entry.page = -1;
}

void StreamCache::trim_pages() {
    std::size_t capacity = 0, live = 0, sparsest = pages_.size();
    for (std::size_t i = 0; i < pages_.size(); ++i) {
        const auto& page = pages_[i];
        if (!page.buffer) continue;
        capacity += page.capacity;
        live += page.live;
        if (static_cast<std::int32_t>(i) != open_page_ &&
            (sparsest == pages_.size() ||
             page.live * pages_[sparsest].capacity < pages_[sparsest].live * page.capacity))
            sparsest = i;
    }
    if (sparsest == pages_.size() || capacity <= std::max<std::size_t>(16u << 20, live * 2 + (1u << 20))) return;
    for (auto& entry : entries_)
        if (entry.second.page == static_cast<std::int32_t>(sparsest)) release(entry.second);
}

void StreamCache::clear() {
    seal_page();
    for (auto& entry : entries_) release(entry.second);
}

GeometryDraw StreamCache::place(Entry& entry, const StreamFormat& format) {
    const auto& elements = entry.stream.indices();
    const auto count = entry.stream.moving().size() / format.moving_stride();
    const bool short_indices = count <= 65535;
    if (entry.page < 0 || (entry.stream.changed_columns() & ~3u)) {
        release(entry);
        const auto& converted = entry.stream.vertices();
        const auto index_bytes = elements.size() * (short_indices ? 2 : 4);
        const auto payload = ((converted.size() + 3) & ~std::size_t{3}) + index_bytes;
        if (open_page_ >= 0 && pages_[open_page_].capacity + payload > (1u << 20)) seal_page();
        if (open_page_ < 0) {
            std::size_t slot = 0;
            while (slot < pages_.size() && pages_[slot].buffer) ++slot;
            if (slot == pages_.size()) pages_.emplace_back();
            pages_[slot] = {objects_.take(GlKind::buffer), 0, 0, std::make_shared<std::vector<std::uint8_t>>()};
            open_page_ = static_cast<std::int32_t>(slot);
        }
        auto& page = pages_[open_page_];
        entry.page = open_page_;
        page.data->resize(align_binding(page.data->size()));
        entry.static_offset = static_cast<std::uint32_t>(page.data->size());
        page.data->insert(page.data->end(), converted.begin(), converted.end());
        page.data->resize((page.data->size() + 3) & ~std::size_t{3});
        entry.index_offset = static_cast<std::uint32_t>(page.data->size());
        page.data->resize(page.data->size() + index_bytes);
        if (short_indices) {
            for (std::size_t i = 0; i < elements.size(); ++i) {
                const auto index = static_cast<std::uint16_t>(elements[i]);
                std::memcpy(page.data->data() + entry.index_offset + i * 2, &index, 2);
            }
        } else std::memcpy(page.data->data() + entry.index_offset, elements.data(), index_bytes);
        entry.payload = static_cast<std::uint32_t>(payload);
        page.capacity = page.data->size();
        page.live += payload;
        stats_.static_stream_bytes += payload;
    }
    if (entry.dynamic_segment != clock_.segment || (entry.stream.changed_columns() & 3u)) {
        const auto& moving = entry.stream.moving();
        entry.dynamic_offset = static_cast<std::uint32_t>(align_binding(dynamic_vertices_.size()));
        dynamic_vertices_.resize(entry.dynamic_offset + moving.size());
        std::memcpy(dynamic_vertices_.data() + entry.dynamic_offset, moving.data(), moving.size());
        entry.dynamic_segment = clock_.segment;
        stats_.vertex_bytes += moving.size();
    }
    return {pages_[entry.page].buffer, format, 0, entry.index_offset, short_indices, true, entry.static_offset,
            entry.dynamic_offset};
}
}
