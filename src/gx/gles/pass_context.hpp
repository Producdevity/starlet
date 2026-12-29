#pragma once

#include "gl_util.hpp"
#include "internal_shaders.hpp"
#include "starlet/gx/gles/renderer.hpp"

#include <array>

namespace starlet::gx::gl {

class ClampSamplers {
public:
    GLuint get(bool linear) {
        if (!names_[0]) {
            glGenSamplers(2, names_);
            for (unsigned i = 0; i < 2; ++i) {
                glSamplerParameteri(names_[i], GL_TEXTURE_MIN_FILTER, i ? GL_LINEAR : GL_NEAREST);
                glSamplerParameteri(names_[i], GL_TEXTURE_MAG_FILTER, i ? GL_LINEAR : GL_NEAREST);
                glSamplerParameteri(names_[i], GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glSamplerParameteri(names_[i], GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            }
        }
        return names_[linear ? 1 : 0];
    }
    void destroy() {
        if (names_[0]) glDeleteSamplers(2, names_);
    }

private:
    GLuint names_[2] = {}; // Nearest, linear.
};

// What the renderer's full-screen passes share. GL thread.
struct PassContext {
    RenderPass& render_pass;
    const InternalShaders& shaders;
    GlesStats& stats;
    const GLuint& vao;
    ClampSamplers samplers;
};
}
