#pragma once

#include "gl_util.hpp"
#include "starlet/gx/gles/renderer.hpp"

namespace starlet::gx::gl {

// Reads textures into buffers with a compute shader. GL thread.
class TexelStore {
public:
    TexelStore(RenderPass& pass, GlesStats& stats) : pass_(pass), stats_(stats) {}
    // As glReadPixels would; offset and stride count texels.
    void store(GLuint texture, GLuint buffer, int x, int y, int width, int height, int offset, int stride);
    void destroy();

private:
    RenderPass& pass_;
    GlesStats& stats_;
    GLuint program_ = 0;
    GLint source_ = -1, offset_ = -1;
};
}
