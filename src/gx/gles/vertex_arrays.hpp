#pragma once

#include "starlet/gx/vertex_stream.hpp"

#include <GLES3/gl32.h>
#include <cstdint>
#include <unordered_map>

namespace starlet::gx::gl {

// GL thread. Points the bound vertex array's attributes into the bound buffer.
void bind_format(const StreamFormat& format, std::uintptr_t base);

inline std::uint32_t format_key(const StreamFormat& f) {
    return std::uint32_t{f.normal_vectors} | (std::uint32_t{f.colors} << 2) | (std::uint32_t{f.texcoords} << 4) |
           (std::uint32_t{f.matrices} << 12) | (std::uint32_t{f.registers} << 13);
}

// GL thread. The vertex arrays of the geometry buffers, by buffer and format.
class VertexArrays {
public:
    // split: the moving attributes come from binding 0, the others from buffer at binding 1.
    GLuint of(GLuint buffer, const StreamFormat& format, bool split) {
        auto& name = names_[(std::uint64_t{buffer} << 32) | format_key(format) | (split ? 1u << 31 : 0)];
        if (!name) name = create(buffer, format, split);
        return name;
    }
    void forget(GLuint buffer);
    void destroy();

private:
    static GLuint create(GLuint buffer, const StreamFormat& format, bool split);
    std::unordered_map<std::uint64_t, GLuint> names_;
};
}
