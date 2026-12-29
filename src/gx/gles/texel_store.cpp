#include "texel_store.hpp"

#include <string>

namespace starlet::gx::gl {

void TexelStore::store(GLuint texture, GLuint buffer, int x, int y, int width, int height, int offset, int stride) {
    if (!program_) {
        const std::string source = R"GLSL(#version 310 es
precision highp float;precision highp int;
layout(local_size_x=64)in;
uniform highp sampler2D uImage;
uniform ivec4 uSource;
uniform int uOffset;
layout(std430,binding=0)writeonly buffer Pack{highp uint texels[];};
void main(){
ivec2 p=ivec2(gl_GlobalInvocationID.xy);if(p.x>=uSource.z)return;
texels[uOffset+p.y*uSource.w+p.x]=packUnorm4x8(texelFetch(uImage,uSource.xy+p,0));
})GLSL";
        program_ = link_shaders({{GL_COMPUTE_SHADER, source}});
        ++stats_.shader_compiles;
        glUseProgram(program_);
        glUniform1i(glGetUniformLocation(program_, "uImage"), 0);
        source_ = glGetUniformLocation(program_, "uSource");
        offset_ = glGetUniformLocation(program_, "uOffset");
    }
    glUseProgram(program_);
    glUniform1i(offset_, offset);
    glUniform4i(source_, x, y, width, stride);
    glActiveTexture(GL_TEXTURE0);
    glBindSampler(0, 0);
    glBindTexture(GL_TEXTURE_2D, texture);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffer);
    glDispatchCompute(GLuint(width + 63) / 64, GLuint(height), 1);
    pass_.end();
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, 0);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
}

void TexelStore::destroy() {
    if (program_) glDeleteProgram(program_);
}
}
