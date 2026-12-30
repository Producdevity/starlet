#include "gl_objects.hpp"

#include <algorithm>
#include <chrono>

namespace starlet::gx::gl {

GLuint GlNames::take(GlKind kind) {
    auto& pool = names_[std::size_t(kind)];
    std::unique_lock<std::mutex> lock(mutex_);
    if (pool.empty()) {
        // The earlier queued refill may finish long before a redundant synchronous task.
        // After a bounded wait, retain the original queue-failure/error-reporting path.
        if (schedule_buffer_refill_ && kind == GlKind::buffer && refilling_)
            changed_.wait_for(lock, std::chrono::milliseconds(100), [&] { return !pool.empty(); });
        if (pool.empty()) {
            lock.unlock();
            execute_([this] { refill(); }, true);
            lock.lock();
        }
    }
    const auto name = pool.back();
    pool.pop_back();
    if (pool.size() < watermark(kind) && !refilling_) {
        refilling_ = true;
        lock.unlock();
        execute_([this] { refill(); }, false);
    }
    return name;
}

void GlNames::prepare_present() {
    if (!schedule_buffer_refill_) return;
    auto& pool = names_[std::size_t(GlKind::buffer)];
    const auto full = capacity(GlKind::buffer);
    std::size_t need;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        need = full - std::min(pool.size(), full);
    }
    if (!need) return;
    GLuint fresh[256];
    glGenBuffers(GLsizei(need), fresh);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pool.insert(pool.end(), fresh, fresh + need);
    }
    // The queued refill still owns refilling_; it recomputes the deficit when it runs.
    changed_.notify_all();
}

void GlNames::refill() {
    std::array<std::size_t, 4> need;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (unsigned i = 0; i < 4; ++i) {
            const auto full = capacity(static_cast<GlKind>(i));
            need[i] = full - std::min(names_[i].size(), full);
        }
    }
    // At most 256 buffer names and 64 of each other kind. No GL storage is allocated.
    GLuint fresh[4][256];
    if (need[0]) glGenTextures(GLsizei(need[0]), fresh[0]);
    if (need[1]) glGenBuffers(GLsizei(need[1]), fresh[1]);
    if (need[2]) glGenSamplers(GLsizei(need[2]), fresh[2]);
    if (need[3]) glGenFramebuffers(GLsizei(need[3]), fresh[3]);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (unsigned i = 0; i < 4; ++i) names_[i].insert(names_[i].end(), fresh[i], fresh[i] + need[i]);
        refilling_ = false;
    }
    changed_.notify_all();
}

void GlNames::destroy() {
    glDeleteTextures(GLsizei(names_[0].size()), names_[0].data());
    glDeleteBuffers(GLsizei(names_[1].size()), names_[1].data());
    glDeleteSamplers(GLsizei(names_[2].size()), names_[2].data());
    glDeleteFramebuffers(GLsizei(names_[3].size()), names_[3].data());
}

void SegmentObjects::retire_texture(GLuint name) {
    if (name)
        retire([this, name] {
            settle_(name);
            glDeleteTextures(1, &name);
        });
}

void SegmentObjects::retire_framebuffer(GLuint name) {
    if (name) retire([name] { glDeleteFramebuffers(1, &name); });
}

void SegmentObjects::retire_buffer(GLuint name) {
    if (name)
        retire([this, name] {
            vertex_arrays_.forget(name);
            glDeleteBuffers(1, &name);
        });
}

void SegmentObjects::run_all() {
    for (auto& operation : creations_) operation();
    for (auto& operation : deletions_) operation();
}
}
