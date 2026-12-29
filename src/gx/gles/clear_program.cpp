#include "clear_program.hpp"

#include <string>

namespace starlet::gx::gl {

void ClearProgram::draw(const std::array<std::array<std::uint8_t, 4>, 16>& tile) {
    if (!program_) {
        program_ = passes_.shaders.link(Internal::clear);
        for (unsigned i = 0; i < 16; ++i)
            colors_[i] = glGetUniformLocation(program_, ("uClear[" + std::to_string(i) + "]").c_str());
    }
    glBindVertexArray(passes_.vao);
    glUseProgram(program_);
    for (unsigned i = 0; i < 16; ++i) glUniform4i(colors_[i], tile[i][0], tile[i][1], tile[i][2], tile[i][3]);
    passes_.render_pass.draw_full_viewport();
}

void ClearProgram::destroy() {
    if (program_) glDeleteProgram(program_);
}
}
