#pragma once

#include "starlet/gx/vertex_stream.hpp"

#include <GLES3/gl32.h>
#include <cstdint>

namespace starlet::gx::gl {

// Where a recorded draw finds its geometry. A copy, because packing moves entries while earlier segments may still
// execute.
struct GeometryDraw {
    GLuint buffer = 0;
    StreamFormat format;
    std::int32_t base_vertex = 0;
    std::uint32_t index_offset = 0;
    bool short_indices = false;
    bool split = false;
    std::uint32_t static_offset = 0, dynamic_offset = 0;
    bool operator==(const GeometryDraw& o) const {
        return buffer == o.buffer && format == o.format && base_vertex == o.base_vertex &&
               index_offset == o.index_offset && short_indices == o.short_indices && split == o.split &&
               static_offset == o.static_offset && dynamic_offset == o.dynamic_offset;
    }
};
}
