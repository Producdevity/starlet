#include "efb_reader.hpp"

#include <cstring>
#include <vector>

namespace starlet::gx::gl {

void EfbReader::read_pixels(int x, int y, int width, int height, std::uint8_t* pixels) const {
    if (efb_.divisor == 1) {
        glReadPixels(x, y, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        return;
    }
    const int left = x / efb_.divisor, bottom = y / efb_.divisor;
    const int columns = (x + width - 1) / efb_.divisor - left + 1, rows = (y + height - 1) / efb_.divisor - bottom + 1;
    std::vector<std::uint8_t> rendered(std::size_t(columns) * rows * 4);
    glReadPixels(left, bottom, columns, rows, GL_RGBA, GL_UNSIGNED_BYTE, rendered.data());
    for (int row = 0; row < height; ++row)
        for (int column = 0; column < width; ++column)
            std::memcpy(pixels + (std::size_t(row) * width + column) * 4,
                        &rendered[(std::size_t((y + row) / efb_.divisor - bottom) * columns +
                                   (x + column) / efb_.divisor - left) *
                                  4],
                        4);
}

void EfbReader::read_depth(int x, int y, int width, int height, std::uint8_t* pixels) {
    surfaces_.create_staging();
    const int left = x / efb_.divisor, bottom = y / efb_.divisor;
    pack(surfaces_.staging_framebuffer, left, bottom, (x + width - 1) / efb_.divisor - left + 1,
         (y + height - 1) / efb_.divisor - bottom + 1);
    x -= left * efb_.divisor;
    y -= bottom * efb_.divisor;
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    pack_tightly();
    read_pixels(x, y, width, height, pixels);
    passes_.render_pass.bind(GL_READ_FRAMEBUFFER, surfaces_.framebuffer);
    gl_check("native D24 pixel query");
}

void EfbReader::pack(GLuint target, int x, int y, int width, int height, int scale, bool with_color,
                     GLuint depth_texture, GLuint color_texture) {
    GLuint& program = programs_[with_color];
    if (!program) {
        program = passes_.shaders.link(Internal::efb_pack, with_color);
        ++passes_.stats.shader_compiles;
        glUseProgram(program);
        glUniform1i(glGetUniformLocation(program, "uDepth"), 0);
        if (with_color) glUniform1i(glGetUniformLocation(program, "uColor"), 1);
        positions_[with_color] = glGetUniformLocation(program, "uPosition");
    }
    fullscreen_state();
    passes_.render_pass.bind(GL_FRAMEBUFFER, target);
    glViewport(0, 0, width, height);
    glBindVertexArray(passes_.vao);
    glUseProgram(program);
    glUniform3i(positions_[with_color], x, y, scale);
    glActiveTexture(GL_TEXTURE1);
    glBindSampler(1, 0);
    glBindTexture(GL_TEXTURE_2D, color_texture ? color_texture : surfaces_.color);
    glActiveTexture(GL_TEXTURE0);
    glBindSampler(0, 0);
    glBindTexture(GL_TEXTURE_2D, depth_texture ? depth_texture : surfaces_.depth);
    passes_.render_pass.draw_full_viewport();
}

void EfbReader::destroy() {
    for (const auto program : programs_)
        if (program) glDeleteProgram(program);
}
}
