#pragma once

#include "efb_shape.hpp"
#include "pass_context.hpp"
#include "starlet/gx/efb_alpha_fill.hpp"
#include "starlet/gx/efb_bloom.hpp"

namespace starlet::gx::gl {

// GL thread.
class Bloom {
public:
    Bloom(const EfbShape& efb, PassContext& passes) : efb_(efb), passes_(passes) {}
    // Exchanges the EFB's colour with the spare one, which keeps the scene while the mask is drawn.
    void swap_scene(GLuint& color);
    void blur(const EfbBloom& p, GLuint mask);
    // Into the bound framebuffer, after blur.
    void add(const EfbBloom& p);
    void destroy();

private:
    void create();
    const EfbShape& efb_;
    PassContext& passes_;
    GLuint scene_ = 0, textures_[3] = {}, framebuffers_[3] = {}, programs_[bloom_programs] = {};
    GLint threshold_ = -1, weights_[2] = {-1, -1}, offsets_[2] = {-1, -1}, intensity_ = -1;
};

// GL thread.
class AlphaFill {
public:
    AlphaFill(const EfbShape& efb, PassContext& passes) : efb_(efb), passes_(passes) {}
    // Into the bound framebuffer, in full-screen state.
    void draw(const EfbAlphaFill& p);
    void destroy();

private:
    const EfbShape& efb_;
    PassContext& passes_;
    GLuint program_ = 0;
    GLint color_ = -1, threshold_ = -1;
};
}
