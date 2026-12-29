#include "write_backs.hpp"
#include "fence.hpp"

#include <algorithm>
#include <stdexcept>

namespace starlet::gx::gl {
namespace {
bool packs_bytes(const TextureCopy& p) {
    const int width = p.destination_width(), height = p.destination_height();
    return texture_copy_sample_format(p) == 1 && width % 8 == 0 && height % 4 == 0 &&
           p.stride == std::size_t(width / 8) * 32;
}
}

void WriteBacks::watch(std::uint32_t token, std::size_t bytes, bool on) {
    const auto found = std::find(ranges_.begin(), ranges_.end(), std::make_pair(token, bytes));
    if (on && found == ranges_.end()) ranges_.emplace_back(token, bytes);
    if (!on && found != ranges_.end()) ranges_.erase(found);
}

bool WriteBacks::watches(std::uint32_t token, std::size_t bytes) const {
    for (const auto& r : ranges_)
        if (token < std::uint64_t{r.first} + r.second && r.first < std::uint64_t{token} + bytes) return true;
    return false;
}

std::uint64_t WriteBacks::newest_in(std::uint32_t token, std::size_t bytes) const {
    std::uint64_t newest = 0;
    for (const auto& w : issued_)
        if (w->token < std::uint64_t{token} + bytes && token < std::uint64_t{w->token} + w->bytes) newest = w->sequence;
    return newest;
}

std::shared_ptr<WriteBack> WriteBacks::create(const TextureCopy& p, std::uint32_t token, std::size_t bytes,
                                              bool threaded) {
    auto w = std::make_shared<WriteBack>();
    w->sequence = ++sequence_;
    w->token = token;
    w->bytes = bytes;
    w->copier = threaded;
    if (threaded) copier_.start();
    w->packed = packs_bytes(p);
    w->width = p.destination_width();
    w->height = w->packed ? p.destination_height() / 4 : p.destination_height();
    return w;
}

void WriteBacks::issue(const std::shared_ptr<WriteBack>& w, const GlesDirect::ResidentTarget& target) {
    w->texture = target.texture;
    w->framebuffer = target.framebuffer;
    issued_.push_back(w);
    if (!w->packed) {
        start_batch();
        start({w});
        return;
    }
    batch_.push_back(w);
    last_batched_ = std::chrono::steady_clock::now();
    if (batch_.size() == 8) start_batch();
}

void WriteBacks::start_idle_batch() {
    if (!batch_.empty() && std::chrono::steady_clock::now() - last_batched_ >= std::chrono::milliseconds(2))
        start_batch();
}

void WriteBacks::start_batch() { start(std::exchange(batch_, {})); }

void WriteBacks::start_through(std::uint64_t sequence) {
    if (!batch_.empty() && batch_.front()->sequence <= sequence) start_batch();
}

void WriteBacks::start(std::vector<std::shared_ptr<WriteBack>> write_backs) {
    if (write_backs.empty()) return;
    auto r = std::make_shared<Readback>();
    r->copier = write_backs.front()->copier;
    for (const auto& w : write_backs) {
        w->row = r->height;
        r->height += w->height;
        r->width = std::max(r->width, w->width);
    }
    r->write_backs = std::move(write_backs);
    start_(std::move(r));
}

WriteBack* WriteBacks::oldest(std::uint64_t through) const {
    return issued_.empty() || issued_.front()->sequence > through ? nullptr : issued_.front().get();
}

void WriteBacks::read_back(const std::shared_ptr<Readback>& r, GLuint next_framebuffer) {
    const auto start = std::chrono::steady_clock::now();
    const GLsizeiptr bytes = GLsizeiptr(r->width) * r->height * 4;
    reuse_released_packs();
    auto spare =
        std::find_if(spare_packs_.begin(), spare_packs_.end(), [&](const auto& b) { return b.second == bytes; });
    if (spare != spare_packs_.end()) {
        r->pack = spare->first;
        spare_packs_.erase(spare);
    } else {
        glGenBuffers(1, &r->pack);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, r->pack);
        glBufferData(GL_PIXEL_PACK_BUFFER, bytes, nullptr, GL_STREAM_READ);
    }
    GLuint texture = r->write_backs.front()->texture, framebuffer = r->write_backs.front()->framebuffer;
    if (r->write_backs.front()->packed) {
        const auto& target = pack_target(r->width, r->height);
        begin_packing(target);
        for (const auto& w : r->write_backs) pack_tiles(*w);
        texture = target.texture;
        framebuffer = target.framebuffer;
    }
    if (gpu_.compute_readback) {
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        texels_.store(texture, r->pack, 0, 0, r->width, r->height, 0, r->width);
    } else {
        glBindBuffer(GL_PIXEL_PACK_BUFFER, r->pack);
        passes_.render_pass.bind(GL_READ_FRAMEBUFFER, framebuffer);
        pack_tightly();
        glReadPixels(0, 0, r->width, r->height, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    }
    passes_.render_pass.bind(GL_FRAMEBUFFER, next_framebuffer);
    r->fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    if (!r->fence) throw std::runtime_error("write-back fence allocation failed");
    fenced_.push_back(r);
    gl_check("texture-copy write-back readback");
    issue_us_.fetch_add(
        std::uint64_t(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count()),
        std::memory_order_relaxed);
}

void WriteBacks::collect(std::uint64_t through, bool flush) {
    while (!fenced_.empty()) {
        auto& r = *fenced_.front();
        const bool forced = r.write_backs.front()->sequence <= through;
        const bool flushing = forced || (flush && !r.flushed);
        const GLbitfield flags = flushing ? GL_SYNC_FLUSH_COMMANDS_BIT : 0;
        if (flags) passes_.render_pass.end();
        const bool done = forced ? retired(r.fence, flags, "texture-copy write-back")
                                 : signalled(glClientWaitSync(r.fence, flags, 0));
        // One flush covers every earlier fence.
        if (flushing)
            for (const auto& f : fenced_) f->flushed = true;
        if (!done) {
            if (forced) throw std::runtime_error("texture-copy write-back did not retire");
            return;
        }
        glDeleteSync(r.fence);
        r.fence = nullptr;
        const GLsizeiptr bytes = GLsizeiptr(r.width) * r.height * 4;
        glBindBuffer(GL_PIXEL_PACK_BUFFER, r.pack);
        r.mapped = static_cast<const std::uint8_t*>(glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, bytes, GL_MAP_READ_BIT));
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        if (!r.mapped) throw std::runtime_error("texture-copy write-back map failed");
        if (r.copier) copier_.push(fenced_.front());
        else copier_.copy_out(r);
        read_.store(r.last(), std::memory_order_release);
        fenced_.pop_front();
        flush = false;
    }
}

void WriteBacks::reuse_released_packs() {
    const auto released = copier_.take_released();
    for (const auto& b : released) {
        glBindBuffer(GL_PIXEL_PACK_BUFFER, b.first);
        glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
        spare_packs_.push_back(b);
        if (spare_packs_.size() > 8) {
            glDeleteBuffers(1, &spare_packs_.front().first);
            spare_packs_.erase(spare_packs_.begin());
        }
    }
    if (!released.empty()) glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
}

const WriteBacks::PackTarget& WriteBacks::pack_target(int width, int height) {
    for (const auto& t : pack_targets_)
        if (t.width == width && t.height == height) return t;
    PackTarget t{width, height, 0, 0};
    glActiveTexture(GL_TEXTURE0);
    glGenTextures(1, &t.texture);
    glBindTexture(GL_TEXTURE_2D, t.texture);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
    glGenFramebuffers(1, &t.framebuffer);
    passes_.render_pass.bind(GL_FRAMEBUFFER, t.framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.texture, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        throw std::runtime_error("write-back packing framebuffer is incomplete");
    // Batch sizes change with the stage.
    if (pack_targets_.size() >= 8) {
        glDeleteFramebuffers(1, &pack_targets_.front().framebuffer);
        glDeleteTextures(1, &pack_targets_.front().texture);
        pack_targets_.erase(pack_targets_.begin());
    }
    pack_targets_.push_back(t);
    return pack_targets_.back();
}

void WriteBacks::begin_packing(const PackTarget& target) {
    if (!program_) {
        program_ = passes_.shaders.link(Internal::tile_pack);
        ++passes_.stats.shader_compiles;
        glUseProgram(program_);
        glUniform1i(glGetUniformLocation(program_, "uCopy"), 0);
        origin_ = glGetUniformLocation(program_, "uOrigin");
    }
    fullscreen_state();
    passes_.render_pass.bind(GL_FRAMEBUFFER, target.framebuffer);
    glBindVertexArray(passes_.vao);
    glUseProgram(program_);
    glActiveTexture(GL_TEXTURE0);
    glBindSampler(0, 0);
}

// In the copy's tiled byte order: pixel (x, w.row + y) holds bytes 4x to 4x + 3 of tile row y.
void WriteBacks::pack_tiles(const WriteBack& w) {
    glViewport(0, w.row, w.width, w.height);
    glUniform2i(origin_, 0, w.row);
    glBindTexture(GL_TEXTURE_2D, w.texture);
    passes_.render_pass.draw_full_viewport();
}

void WriteBacks::destroy() {
    for (const auto& r : fenced_) {
        glDeleteSync(r->fence);
        glDeleteBuffers(1, &r->pack);
    }
    copier_.destroy();
    for (const auto& t : pack_targets_) {
        glDeleteFramebuffers(1, &t.framebuffer);
        glDeleteTextures(1, &t.texture);
    }
    if (program_) glDeleteProgram(program_);
    for (const auto& b : spare_packs_) glDeleteBuffers(1, &b.first);
}
}
