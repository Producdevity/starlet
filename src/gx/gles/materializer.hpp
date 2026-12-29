#pragma once

#include "gl_util.hpp"
#include "gpu_traits.hpp"
#include "starlet/gx/gles/direct.hpp"
#include "texel_store.hpp"

namespace starlet::gx::gl {

// Waits for a resident copy and writes it to the memory it stands for. GL thread.
class Materializer {
public:
    Materializer(RenderPass& pass, const GpuTraits& gpu, TexelStore& texels)
        : pass_(pass), gpu_(gpu), texels_(texels) {}
    void store(const GlesResidentCopy& c);
    void destroy();

private:
    RenderPass& pass_;
    const GpuTraits& gpu_;
    TexelStore& texels_;
    GLuint buffer_ = 0;
    GLsizeiptr capacity_ = 0;
};
}
