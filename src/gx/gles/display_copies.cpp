#include "display_copies.hpp"

#include <algorithm>

namespace starlet::gx::gl {

void DisplayCopies::copy(const DisplayCopy& p, std::uint8_t* destination, bool resident, bool rgb) {
    surfaces_.create_staging();
    create_programs(true);
    fullscreen_state();
    auto xfb = std::find_if(xfbs_.begin(), xfbs_.end(), [&](const auto& x) { return x.data == destination; });
    if (rgb) create_rgb_programs();
    const int texels = rgb ? p.width : p.width / 2;
    if (resident) {
        if (xfb == xfbs_.end() || xfb->width != texels || xfb->height != p.height) {
            if (xfb != xfbs_.end()) {
                presentation_.release(xfb->texture);
                glDeleteFramebuffers(1, &xfb->framebuffer);
                glDeleteTextures(1, &xfb->texture);
                xfbs_.erase(xfb);
            }
            Xfb created{destination, 0, texels, p.height};
            glGenTextures(1, &created.texture);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, created.texture);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, created.width, created.height);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glGenFramebuffers(1, &created.framebuffer);
            passes_.render_pass.bind(GL_FRAMEBUFFER, created.framebuffer);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, created.texture, 0);
            xfbs_.push_back(created);
            xfb = xfbs_.end() - 1;
        }
        presentation_.release(xfb->texture);
        passes_.render_pass.bind(GL_FRAMEBUFFER, xfb->framebuffer);
    } else {
        if (xfb != xfbs_.end()) {
            glDeleteFramebuffers(1, &xfb->framebuffer);
            glDeleteTextures(1, &xfb->texture);
            xfbs_.erase(xfb);
        }
        passes_.render_pass.bind(GL_FRAMEBUFFER, surfaces_.staging_framebuffer);
    }
    glViewport(0, 0, texels, p.height);
    glBindVertexArray(passes_.vao);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, surfaces_.color);
    const bool taps = rgb && p.y == 0 && p.height == efb_.height && p.filter[0] == p.filter[2] &&
                      p.filter[0] + p.filter[1] + p.filter[2] == 64;
    if (taps) {
        glUseProgram(rgb_taps_program_);
        glBindSampler(0, passes_.samplers.get(true));
        glUniform3f(rgb_taps_, float(p.x), 0.0f, float(p.filter[0]) / 32.0f);
    } else {
        glUseProgram(rgb ? rgb_copy_program_ : copy_program_);
        glBindSampler(0, 0);
        glUniform4i(rgb ? rgb_copy_geometry_ : copy_geometry_, p.x, p.y, p.width, p.height);
        glUniform4i(rgb ? rgb_copy_filter_ : copy_filter_, p.filter[0], p.filter[1], p.filter[2],
                    int(p.clamp_top) | (int(p.clamp_bottom) << 1));
    }
    passes_.render_pass.draw_full_viewport();
    glBindSampler(0, 0);
    if (!resident) {
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glPixelStorei(GL_PACK_ROW_LENGTH, p.stride / 4);
        glPixelStorei(GL_PACK_SKIP_ROWS, 0);
        glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
        glReadPixels(0, 0, p.width / 2, p.height, GL_RGBA, GL_UNSIGNED_BYTE, destination);
    }
    gl_check("native EFB to canonical YUYV copy");
}

void DisplayCopies::bind(const FramebufferView& f, bool rgb, Presentation::Frame& shown) {
    surfaces_.create_staging();
    create_programs(false);
    glActiveTexture(GL_TEXTURE0);
    glBindSampler(0, 0);
    const auto xfb = std::find_if(xfbs_.begin(), xfbs_.end(), [&](const auto& x) {
        return x.data == f.bytes.data && x.width == int(rgb ? f.width : f.width / 2) && x.height == int(f.height);
    });
    shown.rgb = rgb && xfb != xfbs_.end();
    shown.texture = xfb != xfbs_.end() ? xfb->texture : surfaces_.staging;
    if (xfb == xfbs_.end()) presentation_.release(surfaces_.staging);
    glBindTexture(GL_TEXTURE_2D, shown.texture);
    if (xfb == xfbs_.end()) {
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, f.stride / 4);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, f.width / 2, f.height, GL_RGBA, GL_UNSIGNED_BYTE, f.bytes.data);
    }
}

void DisplayCopies::draw(const Presentation::Frame& f) const {
    glViewport(f.left, f.bottom, f.width, f.height);
    glUseProgram(f.rgb ? rgb_present_program_ : present_program_);
    if (!f.rgb) {
        glUniform4i(present_source_, f.source_width, f.source_height, 0, 0);
        glUniform4i(present_destination_, f.left, f.bottom, f.width, f.height);
    }
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

void DisplayCopies::create_programs(bool copy) {
    auto& name = copy ? copy_program_ : present_program_;
    if (name) return;
    name = passes_.shaders.link(copy ? Internal::display_copy : Internal::display_present);
    ++passes_.stats.shader_compiles;
    glUseProgram(name);
    glUniform1i(glGetUniformLocation(name, "uImage"), 0);
    if (copy) {
        copy_geometry_ = glGetUniformLocation(name, "uGeometry");
        copy_filter_ = glGetUniformLocation(name, "uFilter");
    } else {
        present_source_ = glGetUniformLocation(name, "uSource");
        present_destination_ = glGetUniformLocation(name, "uDestination");
    }
    gl_check("native display-copy/presentation shader");
}

void DisplayCopies::create_rgb_programs() {
    if (rgb_copy_program_) return;
    rgb_taps_program_ = passes_.shaders.link(Internal::rgb_copy_taps);
    glUseProgram(rgb_taps_program_);
    glUniform1i(glGetUniformLocation(rgb_taps_program_, "uImage"), 0);
    rgb_taps_ = glGetUniformLocation(rgb_taps_program_, "uTaps");
    rgb_copy_program_ = passes_.shaders.link(Internal::rgb_copy);
    rgb_present_program_ = passes_.shaders.link(Internal::rgb_present);
    passes_.stats.shader_compiles += 2;
    glUseProgram(rgb_copy_program_);
    glUniform1i(glGetUniformLocation(rgb_copy_program_, "uImage"), 0);
    rgb_copy_geometry_ = glGetUniformLocation(rgb_copy_program_, "uGeometry");
    rgb_copy_filter_ = glGetUniformLocation(rgb_copy_program_, "uFilter");
    glUseProgram(rgb_present_program_);
    glUniform1i(glGetUniformLocation(rgb_present_program_, "uImage"), 0);
    gl_check("native RGB display-copy/presentation shader");
}

void DisplayCopies::destroy() {
    for (const auto& x : xfbs_) {
        glDeleteFramebuffers(1, &x.framebuffer);
        glDeleteTextures(1, &x.texture);
    }
    for (const auto program :
         {copy_program_, present_program_, rgb_copy_program_, rgb_present_program_, rgb_taps_program_})
        if (program) glDeleteProgram(program);
}

void PresentationHistory::copied(const std::uint8_t* destination) {
    const auto old =
        std::find_if(serials_.begin(), serials_.end(), [&](const auto& entry) { return entry.first == destination; });
    if (old != serials_.end()) serials_.erase(old);
    else if (serials_.size() == 8) serials_.pop_front();
    serials_.emplace_back(destination, ++copies_);
}

bool PresentationHistory::repeats(const std::uint8_t* data, int width, int height, bool black) {
    const Presented next{data, data ? serial(data) : 0, width, height, black};
    if (last_ == next) return true;
    last_ = next;
    return false;
}

std::uint64_t PresentationHistory::serial(const std::uint8_t* data) const {
    for (const auto& [destination, serial] : serials_)
        if (destination == data) return serial;
    return 0;
}
}
