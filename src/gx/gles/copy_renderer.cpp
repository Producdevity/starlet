#include "copy_renderer.hpp"

#include <algorithm>
#include <iterator>
#include <stdexcept>

namespace starlet::gx::gl {
namespace {
// Reused targets keep the swizzle of their last use.
void plain_swizzle(GLuint texture) {
    glBindTexture(GL_TEXTURE_2D, texture);
    set_swizzle(GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA);
}
void set_copy_swizzle(const TextureCopy& p, GLuint texture) {
    const GLint alpha = p.rgba6 ? GL_ALPHA : GL_ONE;
    GLint swizzle[4] = {GL_RED, GL_GREEN, GL_BLUE, p.format == 4 ? GL_ONE : alpha};
    if (p.format == 7) std::fill(swizzle, swizzle + 4, alpha);
    else if (p.format == 1 || p.format >= 8)
        std::fill(swizzle, swizzle + 4, p.format == 9 ? GL_GREEN : p.format == 10 ? GL_BLUE : GL_RED);
    glBindTexture(GL_TEXTURE_2D, texture);
    set_swizzle(swizzle[0], swizzle[1], swizzle[2], swizzle[3]);
}
}

void CopyRenderer::resident_pass(const TextureCopy* plans, const GlesDirect::ResidentTarget* targets, unsigned count) {
    const TextureCopy& p = plans[0];
    const bool fast = rules_.fast_copy(p);
    const bool below = p.split || p.strip;
    if (below && fast && !rules_.blit_copy(p))
        throw std::runtime_error("fast EFB copies into the rows below the frame need the blit");
    if (count > 1) attach_merged(targets, count);
    const GLuint destination = count > 1 ? merge_framebuffer_ : targets[0].framebuffer;
    if (rules_.blit_copy(p)) {
        fullscreen_state();
        // Before the blit: on Mali, changing a target the queued blit writes waits for it.
        glActiveTexture(GL_TEXTURE0);
        for (unsigned i = 0; i < count; ++i) set_copy_swizzle(plans[i], targets[i].texture);
        const int top = p.strip ? EfbLayout::rows : efb_.height;
        passes_.render_pass.bind(GL_READ_FRAMEBUFFER, p.strip                       ? surfaces_.strip_framebuffer
                                                      : surfaces_.color_framebuffer ? surfaces_.color_framebuffer
                                                                                    : surfaces_.framebuffer);
        passes_.render_pass.bind(GL_DRAW_FRAMEBUFFER, destination);
        const GLenum filter = p.half_scale ? GL_LINEAR : GL_NEAREST;
        if (p.split) {
            // Destination row r holds EFB row p.y + r (times two for half scale).
            const int frame_rows = efb_.height - p.y, below = p.height - frame_rows, scale = p.half_scale ? 2 : 1;
            surfaces_.blit({p.x, 0, p.width, frame_rows}, 0, frame_rows / scale, p.destination_width(), 0, filter);
            passes_.render_pass.bind(GL_READ_FRAMEBUFFER, surfaces_.strip_framebuffer);
            surfaces_.blit({p.x, efb_.strip_height - below, p.width, below}, 0, p.destination_height(),
                           p.destination_width(), frame_rows / scale, filter);
        } else
            surfaces_.blit({p.x, top - p.y - p.height, p.width, p.height}, 0, p.destination_height(),
                           p.destination_width(), 0, filter);
        if (count > 1) detach_merged(count);
        passes_.render_pass.bind(GL_FRAMEBUFFER, surfaces_.framebuffer);
        gl_check("resident EFB texture blit");
        return;
    }
    const std::uint32_t mode = rules_.copy_mode(p) | (std::uint32_t(count - 1) << 14);
    auto found = std::find_if(programs_.begin(), programs_.end(), [&](const auto& r) { return r.mode == mode; });
    if (found == programs_.end()) {
        ResidentProgram created;
        created.mode = mode;
        created.name = passes_.shaders.link(Internal::resident_copy, rules_.copy_mode(p), count);
        ++passes_.stats.shader_compiles;
        glUseProgram(created.name);
        glUniform1i(glGetUniformLocation(created.name, "uImage"), 0);
        if (below) glUniform1i(glGetUniformLocation(created.name, "uStrip"), 1);
        created.rect = glGetUniformLocation(created.name, "uRect");
        created.filter = glGetUniformLocation(created.name, "uFilter");
        created.rows = glGetUniformLocation(created.name, "uRows");
        programs_.push_back(created);
        found = std::prev(programs_.end());
    }
    fullscreen_state();
    passes_.render_pass.bind(GL_FRAMEBUFFER, destination);
    glViewport(0, 0, p.destination_width(), p.destination_height());
    glBindVertexArray(passes_.vao);
    glUseProgram(found->name);
    glActiveTexture(GL_TEXTURE0);
    for (unsigned i = 0; i < count; ++i) plain_swizzle(targets[i].texture);
    if (below) {
        glActiveTexture(GL_TEXTURE1);
        glBindSampler(1, 0);
        glBindTexture(GL_TEXTURE_2D, p.depth ? surfaces_.strip_depth : surfaces_.strip_color);
        glActiveTexture(GL_TEXTURE0);
    }
    glBindTexture(GL_TEXTURE_2D, p.depth ? surfaces_.depth : surfaces_.color);
    if (fast) {
        glBindSampler(0, passes_.samplers.get(p.half_scale));
        glUniform3f(found->rect, float(p.x), float(p.y), p.half_scale ? 2.0f : 1.0f);
    } else {
        glBindSampler(0, 0);
        glUniform2i(found->rect, p.x, p.y);
        if (p.filtered()) {
            const auto [top, bottom] = texture_copy_filter_rows(p);
            glUniform3i(found->filter, p.filter[0], p.filter[1], p.filter[2]);
            glUniform2i(found->rows, top, bottom);
        }
    }
    // The copy writes every texel; without this Mali loads the old contents first.
    GLenum outputs[merged_targets];
    for (unsigned i = 0; i < count; ++i) outputs[i] = GL_COLOR_ATTACHMENT0 + i;
    glInvalidateFramebuffer(GL_FRAMEBUFFER, GLsizei(count), outputs);
    passes_.render_pass.draw_full_viewport();
    glBindSampler(0, 0);
    if (count > 1) detach_merged(count);
    gl_check("resident EFB texture copy");
}

void CopyRenderer::strip_pass(const PendingCopy* copies, unsigned count, GLuint source) {
    const auto mode = rules_.strip_mode(copies[0].plan);
    auto found = std::find_if(strip_programs_.begin(), strip_programs_.end(),
                              [&](const auto& s) { return s.mode == mode && s.count == count; });
    if (found == strip_programs_.end()) {
        StripProgram program{mode, count};
        program.name = passes_.shaders.link(Internal::strip_copy, mode, count);
        ++passes_.stats.shader_compiles;
        glUseProgram(program.name);
        glUniform1i(glGetUniformLocation(program.name, "uStrip"), 0);
        program.origins = glGetUniformLocation(program.name, "uOrigins");
        strip_programs_.push_back(program);
        found = std::prev(strip_programs_.end());
    }
    fullscreen_state();
    glActiveTexture(GL_TEXTURE0);
    glBindSampler(0, 0);
    GlesDirect::ResidentTarget targets[strip_targets];
    GLint origins[2 * strip_targets];
    GLenum written[strip_targets];
    for (unsigned i = 0; i < count; ++i) {
        const auto& c = copies[i];
        if (mode) plain_swizzle(c.target.texture);
        else set_copy_swizzle(c.plan, c.target.texture);
        targets[i] = c.target;
        written[i] = GL_COLOR_ATTACHMENT0 + i;
        origins[2 * i] = c.plan.x;
        origins[2 * i + 1] = EfbLayout::rows - 1 - c.plan.y; // EFB rows run down, the strip's up.
    }
    attach_merged(targets, count);
    glInvalidateFramebuffer(GL_FRAMEBUFFER, GLsizei(count), written);
    glViewport(0, 0, copies[0].plan.width, copies[0].plan.height);
    glBindVertexArray(passes_.vao);
    glUseProgram(found->name);
    glUniform2iv(found->origins, GLsizei(count), origins);
    glBindTexture(GL_TEXTURE_2D, source);
    passes_.render_pass.draw_full_viewport();
    detach_merged(count);
    passes_.render_pass.bind(GL_FRAMEBUFFER, surfaces_.framebuffer);
    gl_check("strip texture copies");
}

void CopyRenderer::attach_merged(const GlesDirect::ResidentTarget* targets, unsigned count) {
    if (!merge_framebuffer_) glGenFramebuffers(1, &merge_framebuffer_);
    passes_.render_pass.bind(GL_FRAMEBUFFER, merge_framebuffer_);
    GLenum buffers[strip_targets];
    for (unsigned i = 0; i < count; ++i) {
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, GL_TEXTURE_2D, targets[i].texture, 0);
        buffers[i] = GL_COLOR_ATTACHMENT0 + i;
    }
    glDrawBuffers(GLsizei(count), buffers);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        throw std::runtime_error("merged texture-copy framebuffer is incomplete");
}

void CopyRenderer::detach_merged(unsigned count) {
    passes_.render_pass.bind(GL_DRAW_FRAMEBUFFER, merge_framebuffer_);
    for (unsigned i = 0; i < count; ++i)
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, GL_TEXTURE_2D, 0, 0);
}

void CopyRenderer::destroy() {
    for (const auto& p : programs_) glDeleteProgram(p.name);
    for (const auto& p : strip_programs_)
        if (p.name) glDeleteProgram(p.name);
    if (merge_framebuffer_) glDeleteFramebuffers(1, &merge_framebuffer_);
}
}
