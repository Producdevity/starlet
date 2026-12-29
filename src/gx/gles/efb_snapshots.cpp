#include "efb_snapshots.hpp"
#include "fence.hpp"

#include <algorithm>
#include <iterator>
#include <stdexcept>
#include <utility>

namespace starlet::gx::gl {

EfbSnapshots::Taken EfbSnapshots::take(const EfbRegion& requested, int scale, std::uint64_t writes,
                                       std::shared_ptr<const Pixels> strip_depth) {
    EfbRegion region;
    if (!requested.empty()) {
        // At least one texel, also for a region outside: every peek reads the retained snapshot.
        region.x = std::clamp(requested.x, 0, efb_.width - 1);
        region.y = std::clamp(requested.y, 0, efb_.height - 1);
        region.width = std::max(1, std::min(requested.x + requested.width, efb_.width) - region.x);
        region.height = std::max(1, std::min(requested.y + requested.height, efb_.height) - region.y);
    }
    const auto covers = [](const EfbRegion& held, const EfbRegion& wanted) {
        return held.empty() ||
               (!wanted.empty() && wanted.x >= held.x && wanted.y >= held.y &&
                wanted.x + wanted.width <= held.x + held.width && wanted.y + wanted.height <= held.y + held.height);
    };
    if (last_ >= 0 && last_writes_ == writes && busy_[std::size_t(last_)] && scale_[std::size_t(last_)] == scale &&
        covers(region_[std::size_t(last_)], region)) {
        ++refs_[std::size_t(last_)];
        return {last_, std::nullopt};
    }
    auto free_slot = std::find(busy_.begin(), busy_.end(), false);
    if (free_slot == busy_.end()) {
        if (busy_.size() == slots) return {-1, std::nullopt};
        busy_.push_back(false);
        refs_.push_back(0);
        free_slot = std::prev(busy_.end());
    }
    const auto index = static_cast<std::size_t>(free_slot - busy_.begin());
    *free_slot = true;
    refs_[index] = 1;
    last_ = static_cast<int>(index);
    last_writes_ = writes;
    // Maps whole rows but transfers only the region's columns.
    const int columns = efb_.width / scale, rows = efb_.height / scale;
    int row0 = 0, row_count = rows, column0 = 0, column_count = columns;
    if (!region.empty()) {
        row0 = (efb_.height - region.y - region.height) / scale;
        row_count = (efb_.height - 1 - region.y) / scale - row0 + 1;
        column0 = region.x / scale;
        column_count = (region.x + region.width - 1) / scale - column0 + 1;
    }
    region_[index] = region;
    scale_[index] = scale;
    strip_depth_[index] = std::move(strip_depth);
    mapped_from_[index] = std::size_t(row0) * 2 * std::size_t(columns) * 4;
    mapped_bytes_[index] = std::size_t(row_count) * 2 * std::size_t(columns) * 4;
    const auto generation = generation_[index].fetch_add(1, std::memory_order_relaxed) + 1;
    return {last_, Request{index, generation, scale, row0, row_count, column0, column_count}};
}

void EfbSnapshots::release(int index) {
    auto& refs = refs_[std::size_t(index)];
    if (refs > 1) {
        --refs;
        return;
    }
    refs = 0;
    busy_[std::size_t(index)] = false;
    if (selected_ == index) selected_ = -1;
    if (last_ == index) last_ = -1;
}

void EfbSnapshots::release_all() {
    std::fill(busy_.begin(), busy_.end(), false);
    std::fill(refs_.begin(), refs_.end(), 0u);
    selected_ = -1;
    last_ = -1;
}

bool EfbSnapshots::ready(int index) const {
    if (index < 0 || std::size_t(index) >= slots) return false;
    return readable_[std::size_t(index)].load(std::memory_order_acquire) ==
           generation_[std::size_t(index)].load(std::memory_order_relaxed);
}

const std::uint8_t* EfbSnapshots::pixel(int index, int x, int y, bool color) const {
    if (x < 0 || x >= efb_.width || y < 0 || y >= efb_.height || !ready(index)) return nullptr;
    const auto slot = std::size_t(index);
    if (!region_[slot].contains(x, y)) return nullptr;
    return pixels_[slot] + offset(x, y, color, scale_[slot]) - mapped_from_[slot];
}

void EfbSnapshots::render(const Request& request) {
    const auto index = request.index;
    const int scale = request.scale;
    if (index == snapshots_.size()) snapshots_.emplace_back();
    auto& snapshot = snapshots_[index];
    if (snapshot.ready) {
        glDeleteSync(snapshot.ready);
        snapshot.ready = nullptr;
        pending_.erase(
            std::remove_if(pending_.begin(), pending_.end(), [&](const PendingRead& r) { return r.index == index; }),
            pending_.end());
    }
    if (snapshot.framebuffer && snapshot.scale != scale) {
        if (pixels_[index]) {
            glBindBuffer(GL_PIXEL_PACK_BUFFER, snapshot.pack);
            glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            pixels_[index] = nullptr;
        }
        glDeleteBuffers(1, &snapshot.pack);
        glDeleteFramebuffers(1, &snapshot.framebuffer);
        glDeleteTextures(2, snapshot.textures.data());
        snapshot.pack = snapshot.framebuffer = 0;
        snapshot.textures = {};
    }
    constexpr GLenum targets[]{GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    if (!snapshot.framebuffer) {
        glGenFramebuffers(1, &snapshot.framebuffer);
        pass_.bind(GL_FRAMEBUFFER, snapshot.framebuffer);
        glActiveTexture(GL_TEXTURE0);
        glGenTextures(2, snapshot.textures.data());
        for (int block = 0; block < 2; ++block) {
            glBindTexture(GL_TEXTURE_2D, snapshot.textures[block]);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, efb_.width / scale, efb_.height / scale);
            glFramebufferTexture2D(GL_FRAMEBUFFER, targets[block], GL_TEXTURE_2D, snapshot.textures[block], 0);
        }
        glDrawBuffers(2, targets);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            throw std::runtime_error("EFB snapshot framebuffer is incomplete");
        snapshot.scale = scale;
    }
    pass_.bind(GL_FRAMEBUFFER, snapshot.framebuffer);
    glInvalidateFramebuffer(GL_FRAMEBUFFER, 2, targets);
    reader_.pack(snapshot.framebuffer, 0, 0, efb_.width / scale, efb_.height / scale, scale / efb_.divisor, true);
    if (!snapshot.pack) {
        glGenBuffers(1, &snapshot.pack);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, snapshot.pack);
        glBufferData(GL_PIXEL_PACK_BUFFER, pack_bytes(scale), nullptr, GL_STREAM_READ);
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, snapshot.pack);
    if (pixels_[index]) {
        glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
        pixels_[index] = nullptr;
    }
    if (gpu_.compute_readback) {
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        store(snapshot, request.row0, request.row_count, request.column0, request.column_count);
    } else {
        const int columns = efb_.width / scale;
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        pass_.bind(GL_READ_FRAMEBUFFER, snapshot.framebuffer);
        glPixelStorei(GL_PACK_ROW_LENGTH, 2 * columns);
        glPixelStorei(GL_PACK_SKIP_ROWS, request.row0);
        for (int block = 0; block < 2; ++block) {
            glReadBuffer(targets[block]);
            glPixelStorei(GL_PACK_SKIP_PIXELS, block * columns + request.column0);
            glReadPixels(request.column0, request.row0, request.column_count, request.row_count, GL_RGBA,
                         GL_UNSIGNED_BYTE, nullptr);
        }
        glReadBuffer(targets[0]);
        glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        glPixelStorei(GL_PACK_SKIP_ROWS, 0);
        glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    }
    pass_.bind(GL_READ_FRAMEBUFFER, surfaces_.framebuffer);
    snapshot.ready = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    if (!snapshot.ready) throw std::runtime_error("EFB snapshot fence allocation failed");
    pending_.push_back({index, request.generation});
    gl_check("EFB snapshot");
}

// At a whole readback's offsets.
void EfbSnapshots::store(const Snapshot& snapshot, int row0, int row_count, int column0, int column_count) {
    const int columns = efb_.width / snapshot.scale;
    for (int block = 0; block < 2; ++block)
        texels_.store(snapshot.textures[block], snapshot.pack, column0, row0, column_count, row_count,
                      row0 * 2 * columns + block * columns + column0, 2 * columns);
}

void EfbSnapshots::collect(int wait, bool flush) {
    for (auto it = pending_.begin(); it != pending_.end();) {
        auto& d = snapshots_[it->index];
        const bool forced = int(it->index) == wait;
        const bool flush_now = forced || (flush && it == pending_.begin());
        const GLbitfield flags = flush_now ? GL_SYNC_FLUSH_COMMANDS_BIT : 0;
        if (flags) pass_.end();
        const bool done =
            forced ? retired(d.ready, flags, "EFB snapshot readback") : signalled(glClientWaitSync(d.ready, flags, 0));
        if (!done) {
            if (forced) throw std::runtime_error("EFB snapshot readback did not retire");
            ++it;
            continue;
        }
        glBindBuffer(GL_PIXEL_PACK_BUFFER, d.pack);
        pixels_[it->index] =
            static_cast<const std::uint8_t*>(glMapBufferRange(GL_PIXEL_PACK_BUFFER, GLintptr(mapped_from_[it->index]),
                                                              GLsizeiptr(mapped_bytes_[it->index]), GL_MAP_READ_BIT));
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        if (!pixels_[it->index]) throw std::runtime_error("EFB snapshot readback map failed");
        glDeleteSync(d.ready);
        d.ready = nullptr;
        readable_[it->index].store(it->generation, std::memory_order_release);
        it = pending_.erase(it);
    }
}

void EfbSnapshots::read_pixel(std::size_t index, int x, int y, bool color, std::uint8_t* pixel) {
    const auto& snapshot = snapshots_[index];
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    pack_tightly();
    pass_.bind(GL_READ_FRAMEBUFFER, snapshot.framebuffer);
    glReadBuffer(color ? GL_COLOR_ATTACHMENT1 : GL_COLOR_ATTACHMENT0);
    glReadPixels(x / snapshot.scale, (efb_.height - 1 - y) / snapshot.scale, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    pass_.bind(GL_READ_FRAMEBUFFER, surfaces_.framebuffer);
    gl_check("EFB snapshot region miss");
}

void EfbSnapshots::read_depth(std::size_t index, int x, int y, int width, int height, std::uint8_t* pixels) {
    const auto& snapshot = snapshots_.at(index);
    const int scale = snapshot.scale;
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    pack_tightly();
    pass_.bind(GL_READ_FRAMEBUFFER, snapshot.framebuffer);
    for (int row = 0; row < height; ++row)
        for (int column = 0; column < width; ++column)
            glReadPixels((x + column) / scale, (y + row) / scale, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE,
                         pixels + (std::size_t(row) * width + column) * 4);
    pass_.bind(GL_READ_FRAMEBUFFER, surfaces_.framebuffer);
    gl_check("native D24 snapshot query");
}

void EfbSnapshots::destroy() {
    for (std::size_t i = 0; i < snapshots_.size(); ++i)
        if (pixels_[i]) {
            glBindBuffer(GL_PIXEL_PACK_BUFFER, snapshots_[i].pack);
            glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
        }
    for (const auto& d : snapshots_) {
        if (d.ready) glDeleteSync(d.ready);
        glDeleteBuffers(1, &d.pack);
        glDeleteFramebuffers(1, &d.framebuffer);
        glDeleteTextures(2, d.textures.data());
    }
}
}
