#pragma once

#include "vertex_arrays.hpp"

#include <GLES3/gl32.h>
#include <array>
#include <cstddef>
#include <functional>
#include <mutex>
#include <condition_variable>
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
    explicit GlNames(GlExecutor execute, bool large_buffers = false, bool schedule_buffer_refill = false)
        : execute_(std::move(execute)), large_buffers_(large_buffers), schedule_buffer_refill_(schedule_buffer_refill) {
    }
    GLuint take(GlKind kind);
    // GL thread.
    void prepare() {
        if (large_buffers_) refill();
    }
    void prepare_present();
    void destroy();

private:
    void refill();
    std::size_t capacity(GlKind kind) const { return large_buffers_ && kind == GlKind::buffer ? 256u : 64u; }
    std::size_t watermark(GlKind kind) const { return large_buffers_ && kind == GlKind::buffer ? 128u : 16u; }
    GlExecutor execute_;
    bool large_buffers_, schedule_buffer_refill_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::array<std::vector<GLuint>, 4> names_; // By GlKind.
    bool refilling_ = false;
};

// GL objects of the segment being recorded: created before its draws, deleted after them.
class SegmentObjects {
public:
    // settle ends the use of a texture that something may still be drawing.
    SegmentObjects(GlExecutor execute, std::function<void(GLuint)> settle, VertexArrays& vertex_arrays,
                   bool large_buffers = false, bool schedule_buffer_refill = false)
        : names_(std::move(execute), large_buffers, schedule_buffer_refill), settle_(std::move(settle)),
          vertex_arrays_(vertex_arrays) {}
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
    void prepare_names() { names_.prepare(); }
    void prepare_present_names() { names_.prepare_present(); }
    void destroy_names() { names_.destroy(); }

private:
    GlNames names_;
    std::function<void(GLuint)> settle_;
    VertexArrays& vertex_arrays_;
    std::vector<GlOperation> creations_, deletions_;
};
}
