#include "depth_readbacks.hpp"
#include "fence.hpp"

#include <stdexcept>

namespace starlet::gx::gl {

DepthReadbacks::Taken DepthReadbacks::take(std::uint64_t writes) {
    for (std::size_t i = 0; i < slots_.size(); ++i) {
        auto& d = slots_[i];
        if (d.refs && d.writes == writes) {
            ++d.refs;
            return {int(i), 0};
        }
    }
    std::size_t index = 0;
    while (index < slots_.size() && slots_[index].refs) ++index;
    if (index == slots_.size()) return {-1, 0};
    auto& d = slots_[index];
    d.refs = 1;
    d.writes = writes;
    const auto generation = d.requested.load(std::memory_order_relaxed) + 1;
    d.requested.store(generation, std::memory_order_release);
    return {int(index), generation};
}

const std::uint8_t* DepthReadbacks::pixel(int handle, int x, int y) const {
    if (handle < 0 || handle >= int(slots_.size()) || x < 0 || x >= efb_.width || y < 0 || y >= efb_.height)
        return nullptr;
    const auto& d = slots_[std::size_t(handle)];
    if (!d.ready()) return nullptr;
    return &d.pixels[(std::size_t((efb_.height - 1 - y) / efb_.divisor) * efb_.render_width + x / efb_.divisor) * 4];
}

void DepthReadbacks::render(const Taken& taken) {
    auto& d = slots_[std::size_t(taken.handle)];
    d.fenced = taken.generation;
    const auto bytes = GLsizeiptr(efb_.render_width) * efb_.render_height * 4;
    if (!d.pack) {
        glGenBuffers(1, &d.pack);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, d.pack);
        glBufferData(GL_PIXEL_PACK_BUFFER, bytes, nullptr, GL_STREAM_READ);
    }
    if (d.pixels) {
        glBindBuffer(GL_PIXEL_PACK_BUFFER, d.pack);
        glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
        d.pixels = nullptr;
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    surfaces_.create_staging();
    reader_.pack(surfaces_.staging_framebuffer, 0, 0, efb_.render_width, efb_.render_height);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, d.pack);
    pack_tightly();
    glReadPixels(0, 0, efb_.render_width, efb_.render_height, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    pass_.bind(GL_READ_FRAMEBUFFER, surfaces_.framebuffer);
    if (d.fence) glDeleteSync(d.fence);
    d.fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    if (!d.fence) throw std::runtime_error("EFB depth readback fence allocation failed");
    gl_check("EFB depth readback");
}

bool DepthReadbacks::pending() const {
    for (const auto& d : slots_)
        if (d.fence) return true;
    return false;
}

void DepthReadbacks::collect() {
    for (auto& d : slots_)
        if (d.fence && signalled(glClientWaitSync(d.fence, 0, 0))) map(d);
}

void DepthReadbacks::finish(int handle) {
    auto& d = slots_[std::size_t(handle)];
    if (d.ready() || !d.fence) return;
    pass_.end();
    if (!retired(d.fence, GL_SYNC_FLUSH_COMMANDS_BIT, "EFB depth readback"))
        throw std::runtime_error("EFB depth readback did not retire");
    map(d);
}

void DepthReadbacks::map(Slot& d) {
    const auto bytes = GLsizeiptr(efb_.render_width) * efb_.render_height * 4;
    glBindBuffer(GL_PIXEL_PACK_BUFFER, d.pack);
    d.pixels = static_cast<const std::uint8_t*>(glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, bytes, GL_MAP_READ_BIT));
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    if (!d.pixels) throw std::runtime_error("EFB depth readback could not be mapped");
    glDeleteSync(d.fence);
    d.fence = nullptr;
    gl_check("EFB depth readback map");
    d.published.store(d.fenced, std::memory_order_release);
}

void DepthReadbacks::destroy() {
    for (const auto& d : slots_) {
        if (d.fence) glDeleteSync(d.fence);
        if (d.pack) glDeleteBuffers(1, &d.pack);
    }
}
}
