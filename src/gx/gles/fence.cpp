#include "fence.hpp"
#include "starlet/gx/sync_stats.hpp"

#include <cstdio>
#include <stdexcept>

namespace starlet::gx::gl {

bool retired(GLsync sync, GLbitfield flags, const char* what) {
    for (int second = 0; second < 30; ++second) {
        const GLenum status = glClientWaitSync(sync, second == 0 ? flags : 0, 1000000000);
        if (signalled(status)) {
            if (second) std::fprintf(stderr, "starlet: gles: %s retired after %d s\n", what, second);
            return true;
        }
        if (status != GL_TIMEOUT_EXPIRED) return false;
    }
    return false;
}

void FrameFences::retire() {
    while (fences_.size() >= limit_) {
        sync_stats::Wait blocked("frame-fence (previous frame)");
        pass_.end();
        if (!retired(fences_.front(), GL_SYNC_FLUSH_COMMANDS_BIT, "previous frame"))
            throw std::runtime_error("GLES previous frame did not retire");
        glDeleteSync(fences_.front());
        fences_.pop_front();
    }
}

void FrameFences::add() {
    const auto fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    if (!fence) throw std::runtime_error("GLES frame fence allocation failed");
    fences_.push_back(fence);
}

void FrameFences::destroy() {
    for (const auto& fence : fences_) glDeleteSync(fence);
}
}
