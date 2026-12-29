#include "vertex_arrays.hpp"

namespace starlet::gx::gl {

void bind_format(const StreamFormat& f, std::uintptr_t base) {
    const auto stride = static_cast<GLsizei>(f.stride);
    auto pointer = [&](std::size_t offset) { return reinterpret_cast<const void*>(base + offset); };
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, pointer(0));
    for (unsigned i = 0; i < 3; ++i) {
        if (f.registers) {
            glEnableVertexAttribArray(1 + i);
            glVertexAttribPointer(1 + i, 4, GL_SHORT, GL_FALSE, stride, pointer(f.register_offset() + i * 8u));
        } else if (i < f.normal_vectors) {
            glEnableVertexAttribArray(1 + i);
            glVertexAttribPointer(1 + i, 3, GL_FLOAT, GL_FALSE, stride, pointer(f.normal_offset() + i * 12u));
        } else glDisableVertexAttribArray(1 + i);
    }
    if (f.registers) {
        glEnableVertexAttribArray(15);
        glVertexAttribPointer(15, 4, GL_SHORT, GL_FALSE, stride, pointer(f.register_offset() + 24u));
    } else glDisableVertexAttribArray(15);
    for (unsigned c = 0; c < 2; ++c) {
        if (f.colors & (1u << c)) {
            glEnableVertexAttribArray(4 + c);
            glVertexAttribPointer(4 + c, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, pointer(f.color_offset(c)));
        } else glDisableVertexAttribArray(4 + c);
    }
    for (unsigned t = 0; t < 8; ++t) {
        if (f.texcoords & (1u << t)) {
            glEnableVertexAttribArray(6 + t);
            glVertexAttribPointer(6 + t, 2, GL_FLOAT, GL_FALSE, stride, pointer(f.texcoord_offset(t)));
        } else glDisableVertexAttribArray(6 + t);
    }
    if (f.matrices) {
        glEnableVertexAttribArray(14);
        glVertexAttribIPointer(14, 3, GL_UNSIGNED_INT, stride, pointer(f.matrix_offset()));
    } else glDisableVertexAttribArray(14);
}

GLuint VertexArrays::create(GLuint buffer, const StreamFormat& format, bool split) {
    GLuint name = 0;
    glGenVertexArrays(1, &name);
    glBindVertexArray(name);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    bind_format(format, 0);
    if (split) {
        const auto attribute = [&](GLuint index, GLint size, GLenum type, GLboolean normalized, GLuint offset,
                                   bool integer = false) {
            if (integer) glVertexAttribIFormat(index, size, type, offset);
            else glVertexAttribFormat(index, size, type, normalized, offset);
            glVertexAttribBinding(index, index <= 3 ? 0 : 1);
        };
        attribute(0, 3, GL_FLOAT, GL_FALSE, 0);
        for (unsigned i = 0; i < format.normal_vectors; ++i) attribute(1 + i, 3, GL_FLOAT, GL_FALSE, 12 + i * 12);
        for (unsigned i = 0; i < 2; ++i)
            if (format.colors & (1u << i)) attribute(4 + i, 4, GL_UNSIGNED_BYTE, GL_TRUE, format.color_offset(i));
        for (unsigned i = 0; i < 8; ++i)
            if (format.texcoords & (1u << i)) attribute(6 + i, 2, GL_FLOAT, GL_FALSE, format.texcoord_offset(i));
        if (format.matrices) attribute(14, 3, GL_UNSIGNED_INT, GL_FALSE, format.matrix_offset(), true);
    }
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffer);
    glBindVertexArray(0);
    return name;
}

void VertexArrays::forget(GLuint buffer) {
    for (auto it = names_.begin(); it != names_.end();) {
        if ((it->first >> 32) == buffer) {
            glDeleteVertexArrays(1, &it->second);
            it = names_.erase(it);
        } else ++it;
    }
}

void VertexArrays::destroy() {
    for (const auto& v : names_) glDeleteVertexArrays(1, &v.second);
}
}
