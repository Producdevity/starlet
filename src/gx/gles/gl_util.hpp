#pragma once

#include "starlet/gx/texture.hpp"

#include <GLES3/gl32.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <vector>

namespace starlet::gx::gl {

inline constexpr const char* fullscreen_vertex =
    "#version 310 es\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.0-1.0,0.0,1.0);}";

inline void gl_check(const char* operation) {
    const auto error = glGetError();
    if (error != GL_NO_ERROR)
        throw std::runtime_error(std::string(operation) + ": GLES error " + std::to_string(error));
}

class RenderPass {
public:
    void bind(GLenum target, GLuint framebuffer) {
        if (target != GL_FRAMEBUFFER || framebuffer != bound_) open_ = false;
        if (target != GL_READ_FRAMEBUFFER) bound_ = framebuffer;
        glBindFramebuffer(target, framebuffer);
    }
    void draw_full_viewport() {
        glDrawArrays(GL_TRIANGLES, 0, 3);
        drawn();
    }
    void clear(GLbitfield buffers) {
        glClear(buffers);
        drawn();
    }
    void drawn() {
        if (!open_) {
            open_ = true;
            count(passes);
        }
    }
    void end() { open_ = false; }
    bool open(GLuint framebuffer) const { return open_ && bound_ == framebuffer; }
    static void count(std::atomic<std::uint64_t>& counter) { counter.fetch_add(1, std::memory_order_relaxed); }
    std::atomic<std::uint64_t> passes{0}, switches_avoided{0};

private:
    GLuint bound_ = 0;
    bool open_ = false;
};

// Every channel of every pixel is written: no tests, blending or masks but the depth mask.
inline void fullscreen_state() {
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DITHER);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_RASTERIZER_DISCARD);
    glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glDisable(GL_SAMPLE_COVERAGE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);
}

// Client memory and pixel buffers hold rows without gaps.
inline void pack_tightly() {
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    glPixelStorei(GL_PACK_SKIP_ROWS, 0);
    glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
}
inline void unpack_tightly() {
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
}

inline GLenum wrap(TextureWrap value) {
    switch (value) {
    case TextureWrap::clamp: return GL_CLAMP_TO_EDGE;
    case TextureWrap::repeat: return GL_REPEAT;
    case TextureWrap::mirror: return GL_MIRRORED_REPEAT;
    }
    throw std::runtime_error("invalid admitted texture wrap");
}

inline GLenum min_filter(TextureMinFilter filter) {
    switch (filter) {
    case TextureMinFilter::nearest: return GL_NEAREST;
    case TextureMinFilter::nearest_mip_nearest: return GL_NEAREST_MIPMAP_NEAREST;
    case TextureMinFilter::nearest_mip_linear: return GL_NEAREST_MIPMAP_LINEAR;
    case TextureMinFilter::linear: return GL_LINEAR;
    case TextureMinFilter::linear_mip_nearest: return GL_LINEAR_MIPMAP_NEAREST;
    case TextureMinFilter::linear_mip_linear: return GL_LINEAR_MIPMAP_LINEAR;
    }
    throw std::runtime_error("invalid texture minification filter");
}

inline GLenum blend_factor(unsigned value, bool source) {
    const GLenum factors[] = {GL_ZERO,
                              GL_ONE,
                              static_cast<GLenum>(source ? GL_DST_COLOR : GL_SRC_COLOR),
                              static_cast<GLenum>(source ? GL_ONE_MINUS_DST_COLOR : GL_ONE_MINUS_SRC_COLOR),
                              GL_SRC_ALPHA,
                              GL_ONE_MINUS_SRC_ALPHA,
                              GL_DST_ALPHA,
                              GL_ONE_MINUS_DST_ALPHA};
    if (value >= 8) throw std::runtime_error("invalid admitted blend factor");
    return factors[value];
}

// Applies to the bound 2D texture.
inline void set_swizzle(GLint r, GLint g, GLint b, GLint a) {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, r);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, g);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, b);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, a);
}

inline GLuint compile_shader(GLenum kind, const std::string& source) {
    const auto shader = glCreateShader(kind);
    if (!shader) throw std::runtime_error("GLES shader allocation failed");
    const char* text = source.c_str();
    glShaderSource(shader, 1, &text, nullptr);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[4096]{};
        glGetShaderInfoLog(shader, sizeof log, nullptr, log);
        glDeleteShader(shader);
        throw std::runtime_error(std::string("GLES shader: ") + log);
    }
    return shader;
}

struct ShaderSource {
    GLenum kind;
    const std::string& text;
};

inline GLuint link_shaders(std::initializer_list<ShaderSource> sources,
                           const std::function<void(GLuint)>& before_link = {}) {
    std::vector<GLuint> shaders;
    GLuint program = 0;
    const auto delete_shaders = [&] {
        for (auto shader : shaders) glDeleteShader(shader);
    };
    try {
        for (const auto& source : sources) shaders.push_back(compile_shader(source.kind, source.text));
        program = glCreateProgram();
        if (!program) throw std::runtime_error("GLES program allocation failed");
        for (auto shader : shaders) glAttachShader(program, shader);
        if (before_link) before_link(program);
        glLinkProgram(program);
        GLint ok = 0;
        glGetProgramiv(program, GL_LINK_STATUS, &ok);
        if (!ok) {
            char log[4096]{};
            glGetProgramInfoLog(program, sizeof log, nullptr, log);
            throw std::runtime_error(std::string("GLES link: ") + log);
        }
    } catch (...) {
        delete_shaders();
        if (program) glDeleteProgram(program);
        throw;
    }
    delete_shaders();
    return program;
}

}
