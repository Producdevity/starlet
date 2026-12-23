#pragma once

#include "starlet/gx/transform.hpp"
#include "starlet/gx/vertex.hpp"

#include <cstring>
#include <string>
#include <cmath>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace starlet::gx {

// An interleaved record of the attributes a layout has, in this order: float position (Z 0 for XY),
// float normal or NBT, RGBA8 colours, float ST (T 0 for S only), matrix rows as three words
// (PN|TEX0|TEX1, TEX2-4, TEX5-7), and the TEV registers as signed 16-bit RGBA. Only batched streams,
// whose positions are in eye space, have registers; append_stream_vertices does not write them.
struct StreamFormat {
    std::uint8_t normal_vectors = 0; // 0, 1 (N) or 3 (NBT).
    std::uint8_t colors = 0;         // Bit per color channel.
    std::uint8_t texcoords = 0;      // Bit per texture coordinate.
    bool matrices = false;
    bool registers = false;
    std::uint16_t stride = 12;
    std::uint16_t normal_offset() const { return 12; }
    // Position and normal, the attributes CPU skinning rewrites.
    std::uint16_t moving_stride() const { return static_cast<std::uint16_t>(12 + normal_vectors * 12); }
    std::uint16_t color_offset(unsigned channel) const;
    std::uint16_t texcoord_offset(unsigned coordinate) const;
    std::uint16_t register_offset() const { return static_cast<std::uint16_t>(stride - (registers ? 32 : 0)); }
    std::uint16_t matrix_offset() const { return static_cast<std::uint16_t>(register_offset() - (matrices ? 12 : 0)); }
    bool operator==(const StreamFormat& o) const {
        return normal_vectors == o.normal_vectors && colors == o.colors && texcoords == o.texcoords &&
               matrices == o.matrices && registers == o.registers;
    }
    bool operator!=(const StreamFormat& o) const { return !(*this == o); }
};
StreamFormat stream_format(const VertexLayout&);

class StreamEyeTransform {
public:
    explicit StreamEyeTransform(const float matrix[12]);
    void apply(const float position[3], float out[3]) const {
#if defined(__aarch64__)
        if (!nonfinite_ && std::isfinite(position[0]) && std::isfinite(position[1]) && std::isfinite(position[2])) {
            // Fused in scalar()'s order, so both give the same bits.
            auto eye = vmulq_n_f32(columns_[1], position[1]);
            eye = vfmaq_n_f32(eye, columns_[0], position[0]);
            eye = vfmaq_n_f32(eye, columns_[2], position[2]);
            eye = vaddq_f32(eye, columns_[3]);
            vst1_f32(out, vget_low_f32(eye));
            vst1q_lane_f32(out + 2, eye, 2);
            return;
        }
#endif
        scalar(matrix_.data(), position, out);
    }
private:
    [[gnu::noinline]] static void scalar(const float*, const float*, float*);
    std::array<float, 12> matrix_;
#if defined(__aarch64__)
    float32x4_t columns_[4];
    bool nonfinite_ = false;
#endif
};
// 2^-fraction.
inline float fraction_scale(unsigned fraction) {
    const std::uint32_t bits = (127u - fraction) << 23;
    float scale;
    std::memcpy(&scale, &bits, sizeof scale);
    return scale;
}
// The current matrix rows packed like the per-vertex words, for layouts without matrix indices. The
// top byte of the first word is the normal matrix's (transform_normal_row).
std::array<std::uint32_t, 3> stream_matrix_latches(const State&);

struct StreamResult {
    VertexError error = VertexError::none;
    const char* message = "";
    Topology topology = Topology::triangles;
    std::uint32_t vertices = 0, indices = 0;
    explicit operator bool() const { return error == VertexError::none; }
};
// The bytes a load read from each indexed array, relative to its CP base.
struct StreamArraySpans {
    struct Span { std::size_t first = 0, end = 0; std::uint8_t native_unit = 0; bool host_order = false; };
    std::array<Span, 12> arrays{};
    // False when an element was read through MemoryReader::copy instead of a view.
    bool viewed = true;
};
// Call inside CommandSink::draw. Appends one record per vertex, zeroed for disabled ones, and
// triangle-list indices counted from first_index. Lines, points and partially disabled primitives are
// errors; a failure leaves both vectors as they were.
StreamResult append_stream_vertices(const State&, const Draw&, MemoryReader&, const StreamFormat&,
                                    std::vector<std::uint8_t>& vertices, std::vector<std::uint32_t>& indices,
                                    std::uint32_t first_index, StreamArraySpans* spans = nullptr, std::array<float, 6>* bounds = nullptr);
// The same records for a line or point draw, for expand_lines_points. Disabled vertices are errors.
StreamResult append_stream_records(const State&, const Draw&, MemoryReader&, const StreamFormat&,
                                   std::vector<std::uint8_t>& vertices);

// Converted geometry of one display list and vertex layout. The array bases may change between
// updates; discard the object when the list or the layout changes.
class StreamGeometry {
public:
    StreamResult update(const State&, const Draw&, MemoryReader&, const StreamFormat&);
    // Whole records. Copies in the positions and normals of later updates first.
    const std::vector<std::uint8_t>& vertices();
    // The positions and normals alone, StreamFormat::moving_stride() bytes per record.
    const std::vector<std::uint8_t>& moving() const { return moving_; }
    const std::vector<std::uint32_t>& indices() const { return indices_; }
    std::uint16_t changed_columns() const { return changed_; }
    const std::array<float, 6>& position_bounds() const { return bounds_; }
    std::size_t bytes() const;
    // False when an array may have changed during its conversion; the next update converts it again.
    bool settled() const;
    // Debug text comparing each array's snapshot with memory.
    std::string describe_sources(const State&, MemoryReader&) const;
private:
    struct Array {
        StreamArraySpans::Span span;
        std::uint32_t base = 0, stride = 0;
        std::uint64_t generation = 0;
        bool volatile_data = false;
        bool untrusted = false;
        std::vector<std::uint8_t> bytes;
    };
    std::array<Array, 12> arrays_;
    std::vector<std::uint8_t> vertices_;
    std::vector<std::uint8_t> moving_;
    std::vector<std::uint8_t> flattened_;
    std::vector<std::uint8_t> disabled_;
    std::vector<std::uint32_t> indices_;
    StreamResult result_;
    std::array<float, 6> bounds_{};
    std::uint16_t changed_ = 0;
    bool valid_ = false;
    bool behind_ = false; // moving_ is newer than vertices_.
    unsigned updates_ = 0;
};

} // namespace starlet::gx
