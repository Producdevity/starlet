#include "materializer.hpp"
#include "fence.hpp"
#include "starlet/gx/sync_stats.hpp"

#include <cstdint>
#include <stdexcept>
#include <vector>

namespace starlet::gx::gl {

void Materializer::store(const GlesResidentCopy& c) {
    if (!c.intact()) {
        c.overwritten = true;
        return;
    }
    if (c.landed) return;
    const auto width = c.plan.destination_width(), height = c.plan.destination_height();
    if (!gpu_.compute_readback) {
        std::vector<std::uint8_t> pixels(std::size_t(width) * height * 4);
        pass_.bind(GL_FRAMEBUFFER, c.framebuffer);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        pack_tightly();
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        gl_check("resident texture-copy materialization");
        c.store(pixels);
        return;
    }
    const auto bytes = GLsizeiptr(width) * height * 4;
    if (bytes > capacity_) {
        if (!buffer_) glGenBuffers(1, &buffer_);
        glBindBuffer(GL_COPY_READ_BUFFER, buffer_);
        glBufferData(GL_COPY_READ_BUFFER, bytes, nullptr, GL_STREAM_READ);
        capacity_ = bytes;
    }
    texels_.store(c.texture, buffer_, 0, 0, width, height, 0, width);
    const auto done = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    if (!done) throw std::runtime_error("resident texture-copy fence allocation failed");
    sync_stats::Wait blocked("materialize-fence");
    pass_.end();
    const bool finished = retired(done, GL_SYNC_FLUSH_COMMANDS_BIT, "resident texture-copy materialization");
    glDeleteSync(done);
    if (!finished) throw std::runtime_error("resident texture-copy materialization did not retire");
    glBindBuffer(GL_COPY_READ_BUFFER, buffer_);
    const auto* mapped =
        static_cast<const std::uint8_t*>(glMapBufferRange(GL_COPY_READ_BUFFER, 0, bytes, GL_MAP_READ_BIT));
    if (!mapped) throw std::runtime_error("resident texture-copy materialization map failed");
    // Panfrost maps buffers write-combined, so the encoder reads a cached copy.
    std::vector<std::uint8_t> pixels(mapped, mapped + bytes);
    glUnmapBuffer(GL_COPY_READ_BUFFER);
    glBindBuffer(GL_COPY_READ_BUFFER, 0);
    c.store(pixels);
    gl_check("resident texture-copy materialization");
}

void Materializer::destroy() {
    if (buffer_) glDeleteBuffers(1, &buffer_);
}
}
