#include "gl_objects.hpp"

#include <algorithm>

namespace starlet::gx::gl {
namespace {
// Measured: a scene change uses over 200 names before the GL thread, busy with the last frame, can make new ones.
constexpr std::size_t full = 1024;
}

GLuint GlNames::take(GlKind kind) {
    auto& pool = names_[std::size_t(kind)];
    std::unique_lock<std::mutex> lock(mutex_);
    if (pool.empty()) {
        lock.unlock();
        execute_([this] { refill(); }, true);
        lock.lock();
    }
    const auto name = pool.back();
    pool.pop_back();
    if (pool.size() < full / 2 && !refilling_) {
        refilling_ = true;
        lock.unlock();
        execute_([this] { refill(); }, false);
    }
    return name;
}

void GlNames::refill() {
    std::array<std::size_t, 4> need;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (unsigned i = 0; i < 4; ++i) need[i] = full - std::min(names_[i].size(), full);
    }
    GLuint fresh[4][full];
    if (need[0]) glGenTextures(GLsizei(need[0]), fresh[0]);
    if (need[1]) glGenBuffers(GLsizei(need[1]), fresh[1]);
    if (need[2]) glGenSamplers(GLsizei(need[2]), fresh[2]);
    if (need[3]) glGenFramebuffers(GLsizei(need[3]), fresh[3]);
    std::lock_guard<std::mutex> lock(mutex_);
    for (unsigned i = 0; i < 4; ++i) names_[i].insert(names_[i].end(), fresh[i], fresh[i] + need[i]);
    refilling_ = false;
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
