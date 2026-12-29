#pragma once

#include "gl_util.hpp"

#include <deque>

namespace starlet::gx::gl {

inline bool signalled(GLenum status) { return status == GL_ALREADY_SIGNALED || status == GL_CONDITION_SATISFIED; }
// Mali builds a draw's programs while submitting it, so a fence can take seconds. One still pending after 30 s means
// a lost GPU.
bool retired(GLsync sync, GLbitfield flags, const char* what);

// GL thread. Bounds the presented frames still on the GPU.
class FrameFences {
public:
    explicit FrameFences(RenderPass& pass) : pass_(pass) {}
    void limit(unsigned frames) { limit_ = frames; }
    // Waits for the oldest frames until another fits. The wait and the fence both flush on Mali. Retire before the
    // window is drawn and add after the swap, or the swap callback's drawing becomes a second render pass.
    void retire();
    void add();
    void destroy();

private:
    RenderPass& pass_;
    std::deque<GLsync> fences_; // Oldest first.
    unsigned limit_ = 1;
};
}
