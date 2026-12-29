#pragma once

#include "vertex_arrays.hpp"

#include <GLES3/gl32.h>
#include <array>
#include <cstddef>
#include <functional>
#include <mutex>
#include <utility>
#include <vector>

namespace starlet::gx::gl {

using GlOperation = std::function<void()>;
// Runs an operation on the GL thread after all earlier work, and waits for it if asked.
using GlExecutor = std::function<void(GlOperation, bool wait)>;

enum class GlKind { texture, buffer, sampler, framebuffer };

// Names generated ahead of use, so the recording thread can use objects whose creation is still queued.
class GlNames {
public:
    explicit GlNames(GlExecutor execute) : execute_(std::move(execute)) {}
    GLuint take(GlKind kind);
    // GL thread.
    void destroy();

private:
    void refill();
    GlExecutor execute_;
    std::mutex mutex_;
    std::array<std::vector<GLuint>, 4> names_; // By GlKind.
    bool refilling_ = false;
};

// GL objects of the segment being recorded: created before its draws, deleted after them.
class SegmentObjects {
public:
    // settle ends the use of a texture that something may still be drawing.
    SegmentObjects(GlExecutor execute, std::function<void(GLuint)> settle, VertexArrays& vertex_arrays)
        : names_(std::move(execute)), settle_(std::move(settle)), vertex_arrays_(vertex_arrays) {}
    GLuint take(GlKind kind) { return names_.take(kind); }
    void create(GlOperation operation) { creations_.push_back(std::move(operation)); }
    void retire(GlOperation operation) { deletions_.push_back(std::move(operation)); }
    // Zero is no object.
    void retire_texture(GLuint name);
    void retire_framebuffer(GLuint name);
    void retire_buffer(GLuint name);
    bool empty() const { return creations_.empty() && deletions_.empty(); }
    void swap_creations(std::vector<GlOperation>& other) { creations_.swap(other); }
    void swap_deletions(std::vector<GlOperation>& other) { deletions_.swap(other); }
    // GL thread.
    void run_all();
    void destroy_names() { names_.destroy(); }

private:
    GlNames names_;
    std::function<void(GLuint)> settle_;
    VertexArrays& vertex_arrays_;
    std::vector<GlOperation> creations_, deletions_;
};
}
