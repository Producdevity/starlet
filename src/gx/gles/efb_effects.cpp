#include "efb_effects.hpp"

#include <array>
#include <stdexcept>
#include <utility>

namespace starlet::gx::gl {

void Bloom::create() {
    if (scene_) return;
    const auto storage = [](GLuint& name, int width, int height) {
        glGenTextures(1, &name);
        glBindTexture(GL_TEXTURE_2D, name);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
    };
    storage(scene_, efb_.render_width, efb_.render_height);
    const auto sizes = bloom_sizes(efb_);
    glGenFramebuffers(3, framebuffers_);
    for (unsigned i = 0; i < 3; ++i) {
        storage(textures_[i], sizes[i][0], sizes[i][1]);
        passes_.render_pass.bind(GL_FRAMEBUFFER, framebuffers_[i]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures_[i], 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            throw std::runtime_error("native bloom framebuffer is incomplete");
    }
    for (unsigned i = 0; i < bloom_programs; ++i) {
        programs_[i] = passes_.shaders.link(Internal::bloom, i);
        ++passes_.stats.shader_compiles;
        glUseProgram(programs_[i]);
        glUniform1i(glGetUniformLocation(programs_[i], "uImage"), 0);
    }
    threshold_ = glGetUniformLocation(programs_[0], "uThreshold");
    for (unsigned i = 0; i < 2; ++i) {
        weights_[i] = glGetUniformLocation(programs_[1 + i], "uWeight");
        offsets_[i] = glGetUniformLocation(programs_[1 + i], "uOffsets");
    }
    glUniform1i(glGetUniformLocation(programs_[3], "uCoarse"), 1);
    intensity_ = glGetUniformLocation(programs_[3], "uIntensity");
    gl_check("native bloom resources");
}

void Bloom::swap_scene(GLuint& color) {
    create();
    std::swap(color, scene_);
}

void Bloom::blur(const EfbBloom& p, GLuint mask) {
    fullscreen_state();
    glBindVertexArray(passes_.vao);
    const auto linear = passes_.samplers.get(true);
    glBindSampler(0, linear);
    glBindSampler(1, linear);
    glActiveTexture(GL_TEXTURE0);
    const GLenum attachment = GL_COLOR_ATTACHMENT0;
    const auto pass = [&](unsigned level, GLuint source, int width, int height) {
        passes_.render_pass.bind(GL_FRAMEBUFFER, framebuffers_[level]);
        glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &attachment);
        glViewport(0, 0, width, height);
        glBindTexture(GL_TEXTURE_2D, source);
        passes_.render_pass.draw_full_viewport();
    };
    glUseProgram(programs_[0]);
    glUniform1f(threshold_, p.threshold);
    const auto sizes = bloom_sizes(efb_);
    pass(0, mask, sizes[0][0], sizes[0][1]);
    // GX texture t grows downwards; these levels keep the EFB's lower-left origin.
    std::array<float, 72> offsets{};
    for (unsigned i = 0; i < 12; ++i) {
        offsets[i * 2] = p.level1[i][0];
        offsets[i * 2 + 1] = -p.level1[i][1];
    }
    glUseProgram(programs_[1]);
    glUniform1f(weights_[0], p.level1_weight / 255.0f);
    glUniform2fv(offsets_[0], 12, offsets.data());
    pass(1, textures_[0], sizes[1][0], sizes[1][1]);
    for (unsigned i = 0; i < 36; ++i) {
        offsets[i * 2] = p.level2[i][0];
        offsets[i * 2 + 1] = -p.level2[i][1];
    }
    glUseProgram(programs_[2]);
    glUniform1f(weights_[1], p.level2_weight / 255.0f);
    glUniform2fv(offsets_[1], 36, offsets.data());
    pass(2, textures_[1], sizes[2][0], sizes[2][1]);
}

void Bloom::add(const EfbBloom& p) {
    glViewport(0, 0, efb_.render_width, efb_.render_height);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFunc(GL_ONE, GL_ONE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
    glUseProgram(programs_[3]);
    glUniform1f(intensity_, p.intensity / 255.0f);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, textures_[2]);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, textures_[1]);
    passes_.render_pass.draw_full_viewport();
    glDisable(GL_BLEND);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindSampler(0, 0);
    glBindSampler(1, 0);
    gl_check("native bloom");
    ++passes_.stats.blooms;
}

void Bloom::destroy() {
    for (const auto program : programs_)
        if (program) glDeleteProgram(program);
    glDeleteFramebuffers(3, framebuffers_);
    glDeleteTextures(3, textures_);
    if (scene_) glDeleteTextures(1, &scene_);
}

void AlphaFill::draw(const EfbAlphaFill& p) {
    if (!program_) {
        program_ = passes_.shaders.link(Internal::alpha_fill);
        ++passes_.stats.shader_compiles;
        color_ = glGetUniformLocation(program_, "uColor");
        threshold_ = glGetUniformLocation(program_, "uThreshold");
    }
    glViewport(0, 0, efb_.render_width, efb_.render_height);
    glBindVertexArray(passes_.vao);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ZERO);
    glUseProgram(program_);
    glUniform4f(color_, p.color[0] / 255.0f, p.color[1] / 255.0f, p.color[2] / 255.0f, p.color[3] / 255.0f);
    glUniform1f(threshold_, (p.threshold + 0.5f) / 255.0f);
    passes_.render_pass.draw_full_viewport();
    glDisable(GL_BLEND);
    gl_check("EFB fill by alpha");
}

void AlphaFill::destroy() {
    if (program_) glDeleteProgram(program_);
}
}
