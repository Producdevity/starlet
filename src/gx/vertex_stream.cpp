#include "starlet/gx/vertex_stream.hpp"
#include "float_array.hpp"
#include "primitive.hpp"
#include "words.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <limits>
#include <unordered_map>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace starlet::gx {
StreamEyeTransform::StreamEyeTransform(const float matrix[12]) {
    std::copy_n(matrix, 12, matrix_.data());
#if defined(__aarch64__)
    for (auto value : matrix_) nonfinite_ |= !std::isfinite(value);
    for (unsigned column = 0; column < 4; ++column) {
        const float values[4] = {matrix[column], matrix[4 + column], matrix[8 + column], 0};
        columns_[column] = vld1q_f32(values);
    }
#endif
}
void StreamEyeTransform::scalar(const float* m, const float* position, float* out) {
    for (unsigned k = 0; k < 3; ++k) {
        const float* row = m + k * 4;
#if defined(__aarch64__)
        // apply() fuses, and an unoptimised build would not fuse a plain sum.
        out[k] = std::fma(row[2], position[2], std::fma(row[0], position[0], row[1] * position[1])) + row[3];
#else
        out[k] = row[0] * position[0] + row[1] * position[1] + row[2] * position[2] + row[3];
#endif
    }
}

namespace {
constexpr std::size_t numeric_size[] = {1, 1, 2, 2, 4};
constexpr std::size_t color_size[] = {2, 3, 4, 2, 3, 4};

bool indexed(const Attribute& a) { return a.mode == AttributeMode::index8 || a.mode == AttributeMode::index16; }
std::uint8_t expand(unsigned value, unsigned width) {
    return static_cast<std::uint8_t>((value << (8 - width)) | (value >> (2 * width - 8)));
}

struct Input {
    enum Kind : std::uint8_t { numbers, color } kind;
    std::uint8_t format;
    std::uint8_t index_bytes; // 0 for direct data.
    std::uint8_t vectors;
    std::uint8_t components; // Per vector.
    std::uint8_t width;      // In output floats.
    std::uint8_t unit;       // Of the format.
    std::uint8_t native_unit;
    bool host_order;
    std::uint8_t array;
    std::uint16_t output;
    std::uint32_t fifo_offset; // Within a FIFO vertex record.
    std::uint32_t element_bytes;
    float scale;
    std::uint32_t base, stride;
    const std::uint8_t* data;
    std::size_t size;
};

struct Arrays {
    MemoryReader& memory;
    StreamArraySpans* spans;
    std::array<std::uint8_t, 36> scratch;
    [[gnu::noinline]] const std::uint8_t* read(const Input& in, std::uint16_t element, std::size_t offset,
                                               std::size_t size, bool& native) {
        const std::uint64_t relative = std::uint64_t{element} * in.stride + offset;
        const unsigned native_unit = in.host_order ? in.unit : in.native_unit;
        if (in.data && relative <= in.size && size <= in.size - relative &&
            (!native_unit || (native_unit == in.unit && !((relative | size) & (in.unit - 1u))))) {
            native = native_unit != 0;
            if (spans) {
                auto& span = spans->arrays[in.array];
                if (span.first == span.end) {
                    span.first = relative;
                    span.end = relative + size;
                } else {
                    span.first = std::min<std::size_t>(span.first, relative);
                    span.end = std::max<std::size_t>(span.end, relative + size);
                }
                span.native_unit = static_cast<std::uint8_t>(native_unit);
                span.host_order = in.host_order;
            }
            return in.data + relative;
        }
        if (spans) spans->viewed = false;
        if (std::uint64_t{in.base} + relative + size > (std::uint64_t{1} << 32) ||
            !memory.copy(static_cast<std::uint32_t>(in.base + relative), scratch.data(), size))
            return nullptr;
        native = false;
        return scratch.data();
    }
};

struct InPlace {
    const std::uint8_t* data = nullptr; // Null when every element needs Arrays::read.
    std::size_t size = 0, first = std::numeric_limits<std::size_t>::max(), end = 0;
    bool native = false;
    bool bounded = false;
    explicit InPlace(const Input& in, bool known_span = false) {
        const unsigned native_unit = in.host_order ? in.unit : in.native_unit;
        if (!in.data || (native_unit && (native_unit != in.unit || ((in.stride | in.element_bytes) & (in.unit - 1u)))))
            return;
        data = in.data;
        size = in.size;
        native = native_unit != 0;
        bounded = known_span;
    }
    // Null when the element needs Arrays::read.
    const std::uint8_t* find(const Input& in, std::uint16_t element, std::size_t offset, std::size_t bytes) {
        const std::size_t relative = std::size_t{element} * in.stride + offset;
        if (bounded) return data + relative;
        if (!data || relative > size || bytes > size - relative) return nullptr;
        first = std::min(first, relative);
        end = std::max(end, relative + bytes);
        return data + relative;
    }
    void finish(const Input& in, StreamArraySpans* spans) const {
        if (!spans || first >= end) return;
        auto& span = spans->arrays[in.array];
        if (span.first == span.end) {
            span.first = first;
            span.end = end;
        } else {
            span.first = std::min(span.first, first);
            span.end = std::max(span.end, end);
        }
        span.native_unit = static_cast<std::uint8_t>(in.host_order ? in.unit : in.native_unit);
        span.host_order = in.host_order;
    }
};

template <unsigned Format> void convert(const std::uint8_t* p, unsigned count, float scale, bool native, float* out) {
#if defined(__aarch64__)
    if constexpr (Format == 2 || Format == 3) {
        if (count == 2 || count == 3) {
            std::uint64_t bits = 0;
            std::memcpy(&bits, p, count * 2);
            auto bytes = vcreate_u8(bits);
            if (!native) bytes = vrev16_u8(bytes);
            float32x4_t values;
            if constexpr (Format == 3) values = vcvtq_f32_s32(vmovl_s16(vreinterpret_s16_u8(bytes)));
            else values = vcvtq_f32_u32(vmovl_u16(vreinterpret_u16_u8(bytes)));
            values = vmulq_n_f32(values, scale);
            vst1_f32(out, vget_low_f32(values));
            if (count == 3) vst1q_lane_f32(out + 2, values, 2);
            return;
        }
    } else if constexpr (Format == 4) {
        if (count == 2 || count == 3) {
            auto bytes = vld1_u8(p);
            if (!native) bytes = vrev32_u8(bytes);
            vst1_u8(reinterpret_cast<std::uint8_t*>(out), bytes);
            if (count == 3) {
                std::uint32_t word;
                if (native) std::memcpy(&word, p + 8, 4);
                else word = be32(p + 8);
                std::memcpy(out + 2, &word, 4);
            }
            return;
        }
    }
#endif
    for (unsigned i = 0; i < count; ++i) {
        if constexpr (Format == 0) {
            out[i] = p[i] * scale;
        } else if constexpr (Format == 1) {
            out[i] = static_cast<std::int8_t>(p[i]) * scale;
        } else if constexpr (Format == 2 || Format == 3) {
            std::uint16_t word;
            if (native) std::memcpy(&word, p + i * 2, 2);
            else word = be16(p + i * 2);
            out[i] = (Format == 3 ? int{static_cast<std::int16_t>(word)} : int{word}) * scale;
        } else {
            std::uint32_t word;
            if (native) std::memcpy(&word, p + i * 4, 4);
            else word = be32(p + i * 4);
            std::memcpy(out + i, &word, 4);
        }
    }
}
template <unsigned Format> void convert_color(const std::uint8_t* p, std::uint8_t* out) {
    if constexpr (Format == 0) {
        const auto w = be16(p);
        out[0] = expand(w >> 11, 5);
        out[1] = expand((w >> 5) & 63, 6);
        out[2] = expand(w & 31, 5);
        out[3] = 255;
    } else if constexpr (Format == 1 || Format == 2) {
        out[0] = p[0];
        out[1] = p[1];
        out[2] = p[2];
        out[3] = 255;
    } else if constexpr (Format == 3) {
        const auto w = be16(p);
        out[0] = expand(w >> 12, 4);
        out[1] = expand((w >> 8) & 15, 4);
        out[2] = expand((w >> 4) & 15, 4);
        out[3] = expand(w & 15, 4);
    } else if constexpr (Format == 4) {
        const auto w = (std::uint32_t{p[0]} << 16) | (std::uint32_t{p[1]} << 8) | p[2];
        out[0] = expand(w >> 18, 6);
        out[1] = expand((w >> 12) & 63, 6);
        out[2] = expand((w >> 6) & 63, 6);
        out[3] = expand(w & 63, 6);
    } else std::memcpy(out, p, 4);
}

void extend_bounds(std::array<float, 6>& box, const float* position) {
    for (unsigned k = 0; k < 3; ++k) {
        box[k] = std::min(box[k], position[k]);
        box[k + 3] = std::max(box[k + 3], position[k]);
    }
}

struct Column {
    const Input& in;
    const std::uint8_t* fifo;
    std::size_t fifo_stride;
    std::uint8_t* out;
    std::size_t out_stride;
    std::size_t count;
    const std::uint8_t* disabled;
    Arrays& arrays;
    bool bounded = false;
    std::array<float, 6>* bounds = nullptr;
};
#if defined(__aarch64__)
using UnalignedFloat [[gnu::aligned(1), gnu::may_alias]] = float;
#endif
// Components is 0 when only known at run time.
template <unsigned IndexBytes, unsigned Format, unsigned Components> bool numbers_column(const Column& c) {
    const auto& in = c.in;
    const unsigned components = Components ? Components : in.components;
    InPlace array(in, c.bounded);
    std::size_t start = 0;
    if constexpr (IndexBytes && Format == 4 && (Components == 2 || Components == 3)) {
        if (c.count && !c.disabled && in.vectors == 1 && array.data && in.width == Components &&
            in.element_bytes == Components * 4u) {
            const FloatArray floats{{array.data, array.size}, in.stride,     array.native,
                                    c.fifo + in.fifo_offset,  c.fifo_stride, c.count};
            FloatArray::Output output{c.out + in.output, c.out_stride, c.arrays.spans && !c.bounded};
            start = floats.gather<IndexBytes, Components>(c.bounds, &output);
            array.first = output.first;
            array.end = output.end;
        }
    }
#if defined(__aarch64__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    // The usual format of CPU-skinned positions and normals. Loads that would leave the array go to the loop below.
    if constexpr (IndexBytes == 2 && (Format == 1 || Format == 3) && Components == 3) {
        if (!c.disabled && in.vectors == 1 && array.data && in.width == 3 && array.size >= 8) {
            const std::uint8_t* const data = array.data;
            const std::size_t last = array.size - 8, stride = in.stride;
            const bool swap = !array.native;
            const float scale = in.scale;
            std::size_t first = array.first, end = array.end;
            const std::uint8_t* cursor = c.fifo + in.fifo_offset;
            std::uint8_t* target = c.out + in.output;
            auto low = vdupq_n_f32(INFINITY), high = vdupq_n_f32(-INFINITY);
            for (; start < c.count; ++start, cursor += c.fifo_stride, target += c.out_stride) {
                const std::size_t relative = std::size_t{be16(cursor)} * stride;
                if (relative > last) break;
                auto bytes = vld1_u8(data + relative);
                int16x8_t halves;
                if constexpr (Format == 1) halves = vmovl_s8(vreinterpret_s8_u8(bytes));
                else halves = vcombine_s16(vreinterpret_s16_u8(swap ? vrev16_u8(bytes) : bytes), vdup_n_s16(0));
                const auto values = vmulq_n_f32(vcvtq_f32_s32(vmovl_s16(vget_low_s16(halves))), scale);
                first = std::min(first, relative);
                end = std::max(end, relative + in.element_bytes);
                low = vminq_f32(low, values);
                high = vmaxq_f32(high, values);
                vst1_u8(target, vreinterpret_u8_f32(vget_low_f32(values)));
                *reinterpret_cast<UnalignedFloat*>(target + 8) = vgetq_lane_f32(values, 2);
            }
            if (!c.bounded) {
                array.first = first;
                array.end = end;
            }
            if (c.bounds && start) {
                float box[8];
                vst1q_f32(box, low);
                vst1q_f32(box + 4, high);
                for (unsigned k = 0; k < 3; ++k) {
                    (*c.bounds)[k] = std::min((*c.bounds)[k], box[k]);
                    (*c.bounds)[k + 3] = std::max((*c.bounds)[k + 3], box[k + 4]);
                }
            }
        }
    }
#endif
    for (std::size_t i = start; i < c.count; ++i) {
        if (c.disabled && c.disabled[i]) {
            if (c.bounds) {
                float position[3];
                std::memcpy(position, c.out + i * c.out_stride, sizeof position);
                extend_bounds(*c.bounds, position);
            }
            continue;
        }
        const auto* cursor = c.fifo + i * c.fifo_stride + in.fifo_offset;
        float values[9];
        unsigned filled = components;
        if constexpr (IndexBytes != 0) {
            for (unsigned v = 0; v < in.vectors; ++v) {
                const std::uint16_t element = IndexBytes == 1 ? cursor[v] : be16(cursor + v * 2);
                bool native = array.native;
                const auto* data = array.find(in, element, v * in.element_bytes, in.element_bytes);
                if (!data && !(data = c.arrays.read(in, element, v * in.element_bytes, in.element_bytes, native))) {
                    array.finish(in, c.arrays.spans);
                    return false;
                }
                convert<Format>(data, components, in.scale, native, values + v * components);
            }
            filled = components * in.vectors;
        } else {
            convert<Format>(cursor, components, in.scale, false, values);
        }
        for (unsigned k = filled; k < in.width; ++k) values[k] = 0;
        if (c.bounds) extend_bounds(*c.bounds, values);
        auto* target = c.out + i * c.out_stride + in.output;
        switch (in.width) {
        case 2: std::memcpy(target, values, 8); break;
        case 3: std::memcpy(target, values, 12); break;
        case 9: std::memcpy(target, values, 36); break;
        default: std::memcpy(target, values, in.width * 4u); break;
        }
    }
    array.finish(in, c.arrays.spans);
    return true;
}
template <unsigned IndexBytes, unsigned Format> bool color_column(const Column& c) {
    const auto& in = c.in;
    InPlace array(in, c.bounded);
    std::size_t start = 0;
    if constexpr (Format == 5) {
        if (!c.disabled && IndexBytes && array.data) {
            const FloatArray words{{array.data, array.size}, in.stride,     true,
                                   c.fifo + in.fifo_offset,  c.fifo_stride, c.count};
            FloatArray::Output output{c.out + in.output, c.out_stride, c.arrays.spans && !c.bounded};
            start = words.gather<IndexBytes, 1>(nullptr, &output);
            array.first = output.first;
            array.end = output.end;
        } else if (!c.disabled && !IndexBytes) {
            const auto* from = c.fifo + in.fifo_offset;
            auto* to = c.out + in.output;
            const std::size_t count = c.count, from_stride = c.fifo_stride, to_stride = c.out_stride;
            for (; start < count; ++start) std::memcpy(to + start * to_stride, from + start * from_stride, 4);
        }
    }
    for (std::size_t i = start; i < c.count; ++i) {
        if (c.disabled && c.disabled[i]) continue;
        const auto* data = c.fifo + i * c.fifo_stride + in.fifo_offset;
        if constexpr (IndexBytes != 0) {
            const std::uint16_t element = IndexBytes == 1 ? data[0] : be16(data);
            bool native = false;
            data = array.find(in, element, 0, in.element_bytes);
            if (!data && !(data = c.arrays.read(in, element, 0, in.element_bytes, native))) {
                array.finish(in, c.arrays.spans);
                return false;
            }
        }
        convert_color<Format>(data, c.out + i * c.out_stride + in.output);
    }
    array.finish(in, c.arrays.spans);
    return true;
}
using ColumnFunction = bool (*)(const Column&);
template <unsigned IndexBytes, unsigned Components>
constexpr ColumnFunction numbers_columns[] = {
    numbers_column<IndexBytes, 0, Components>, numbers_column<IndexBytes, 1, Components>,
    numbers_column<IndexBytes, 2, Components>, numbers_column<IndexBytes, 3, Components>,
    numbers_column<IndexBytes, 4, Components>};
template <unsigned Components> ColumnFunction numbers_function(const Input& in) {
    return in.index_bytes == 0   ? numbers_columns<0, Components>[in.format]
           : in.index_bytes == 1 ? numbers_columns<1, Components>[in.format]
                                 : numbers_columns<2, Components>[in.format];
}
template <unsigned IndexBytes>
constexpr ColumnFunction color_columns[] = {color_column<IndexBytes, 0>, color_column<IndexBytes, 1>,
                                            color_column<IndexBytes, 2>, color_column<IndexBytes, 3>,
                                            color_column<IndexBytes, 4>, color_column<IndexBytes, 5>};
ColumnFunction column_function(const Input& in) {
    if (in.kind == Input::color)
        return in.index_bytes == 0   ? color_columns<0>[in.format]
               : in.index_bytes == 1 ? color_columns<1>[in.format]
                                     : color_columns<2>[in.format];
    return in.components == 3   ? numbers_function<3>(in)
           : in.components == 2 ? numbers_function<2>(in)
                                : numbers_function<0>(in);
}
}

std::uint16_t StreamFormat::color_offset(unsigned channel) const {
    unsigned offset = 12 + normal_vectors * 12u;
    for (unsigned i = 0; i < channel; ++i)
        if (colors & (1u << i)) offset += 4;
    return static_cast<std::uint16_t>(offset);
}
std::uint16_t StreamFormat::texcoord_offset(unsigned coordinate) const {
    unsigned offset = color_offset(2);
    for (unsigned i = 0; i < coordinate; ++i)
        if (texcoords & (1u << i)) offset += 8;
    return static_cast<std::uint16_t>(offset);
}

StreamFormat stream_format(const VertexLayout& layout) {
    StreamFormat f;
    if (layout.normal.mode != AttributeMode::none) f.normal_vectors = layout.normal.components == 9 ? 3 : 1;
    for (unsigned i = 0; i < 2; ++i)
        if (layout.colors[i].mode != AttributeMode::none) f.colors |= 1u << i;
    for (unsigned i = 0; i < 8; ++i)
        if (layout.texcoords[i].mode != AttributeMode::none) f.texcoords |= 1u << i;
    for (bool explicit_index : layout.matrix_indices) f.matrices |= explicit_index;
    f.stride = f.texcoord_offset(8);
    if (f.matrices) f.stride = static_cast<std::uint16_t>(f.stride + 12);
    return f;
}

std::array<std::uint32_t, 3> stream_matrix_latches(const State& state) {
    std::array<std::uint32_t, 3> words{};
    for (unsigned i = 0; i < 9; ++i)
        words[i / 3] |= std::uint32_t{state.matrix_index(static_cast<std::uint8_t>(i))} << ((i % 3) * 8);
    words[0] |= std::uint32_t{transform_normal_row(state.matrix_index(0))} << 24;
    return words;
}

namespace {
// False leaves the draw to the column readers.
bool gather_float_records(const Input& position, const Input& normal, const Input& texcoord, const Draw& draw,
                          std::uint8_t* out, std::array<float, 6>* bounds) {
    if (position.array != 0 || normal.array != 1 || texcoord.array < 4 || position.components != 3 ||
        normal.components != 3 || texcoord.components != 2)
        return false;
    for (const auto* in : {&position, &normal, &texcoord})
        if (in->index_bytes != 2 || in->format != 4 || in->vectors != 1) return false;
    const InPlace p(position), n(normal), t(texcoord);
    if (!p.data || !n.data || !t.data || p.native != n.native || p.native != t.native) return false;
    const auto* fifo = draw.vertices.data;
    FloatBounds box;
    for (std::size_t i = 0; i < draw.vertex_count; ++i, fifo += 6, out += 32) {
        const auto index = be16(fifo);
        const auto a = index * position.stride, b = be16(fifo + 2) * normal.stride,
                   c = be16(fifo + 4) * texcoord.stride;
        if (index == 0xffff || a + 12 > p.size || b + 12 > n.size || c + 8 > t.size) return false;
        std::uint32_t words[8];
        std::memcpy(words, p.data + a, 12);
        std::memcpy(words + 3, n.data + b, 12);
        std::memcpy(words + 6, t.data + c, 8);
        if (!p.native && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
            for (auto& word : words) word = __builtin_bswap32(word);
        std::memcpy(out, words, 32);
        if (bounds) box.extend(words);
    }
    if (bounds) box.store(*bounds);
    return true;
}

// Disabled vertices get zeroed records.
StreamResult convert_records(const State& state, const Draw& draw, MemoryReader& memory, const StreamFormat& format,
                             std::vector<std::uint8_t>& vertices, StreamArraySpans* spans,
                             std::vector<std::uint8_t>& disabled, std::uint16_t columns = 0xfff, bool overwrite = false,
                             const StreamArraySpans* known_spans = nullptr,
                             const std::vector<std::uint8_t>* known_disabled = nullptr,
                             std::array<float, 6>* bounds = nullptr, std::uint32_t records = 0,
                             std::uint8_t* moving = nullptr) {
    const std::uint32_t count = records ? records : draw.vertex_count;
    StreamResult result;
    auto fail = [&](VertexError error, const char* message) {
        result.error = error;
        result.message = message;
        return result;
    };
    const auto& layout = draw.layout;
    if (stream_format(layout) != format)
        return fail(VertexError::invalid_layout, "stream format does not match draw layout");
    if ((draw.vertices.size && !draw.vertices.data) || draw.vertices.size != layout.stride * count)
        return fail(VertexError::invalid_input, "GX draw byte count does not match its vertex layout");
    for (const auto& a : layout.colors)
        if (a.mode != AttributeMode::none && ((a.format < 3) != (a.components == 3)))
            return fail(VertexError::unsupported_layout, "GX color format and component count disagree");

    Input inputs[12];
    unsigned input_count = 0;
    const auto matrix_bytes =
        static_cast<std::uint32_t>(std::count(layout.matrix_indices.begin(), layout.matrix_indices.end(), true));
    std::uint32_t fifo_offset = matrix_bytes;
    auto add = [&](const Attribute& a, Input::Kind kind, unsigned array, std::uint16_t output) -> Input& {
        auto& in = inputs[input_count++];
        in.fifo_offset = fifo_offset;
        fifo_offset += static_cast<std::uint32_t>(a.fifo_bytes);
        in.kind = kind;
        in.format = a.format;
        in.index_bytes = a.mode == AttributeMode::index8 ? 1 : (a.mode == AttributeMode::index16 ? 2 : 0);
        in.vectors = 1;
        in.components = a.components;
        in.width = 0;
        in.unit = 0;
        in.native_unit = 0;
        in.host_order = false;
        in.array = static_cast<std::uint8_t>(array);
        in.output = output;
        in.element_bytes = 0;
        in.scale = 1;
        in.base = in.stride = 0;
        in.data = nullptr;
        in.size = 0;
        if (in.index_bytes && (columns & (1u << array))) {
            in.base = state.cp(static_cast<std::uint8_t>(0xa0 + array));
            in.stride = state.cp(static_cast<std::uint8_t>(0xb0 + array)) & 255;
            const auto view = memory.array_view(in.base);
            in.data = view.bytes.data;
            in.size = view.bytes.size;
            in.native_unit = view.native_unit;
            in.host_order = view.host_order;
        }
        return in;
    };
    auto add_numbers = [&](const Attribute& a, unsigned array, bool normal, std::uint16_t output) {
        if (a.mode == AttributeMode::none) return;
        auto& in = add(a, Input::numbers, array, output);
        if (in.index_bytes) in.vectors = a.indices;
        in.components = static_cast<std::uint8_t>(a.components / in.vectors);
        const unsigned fraction = !normal && a.format < 2 && !layout.byte_dequant ? 0 : a.fraction_bits;
        in.scale = fraction_scale(fraction);
        in.element_bytes = static_cast<std::uint32_t>(in.components * numeric_size[a.format]);
        in.width = static_cast<std::uint8_t>(array == 0 ? 3 : (array == 1 ? format.normal_vectors * 3u : 2));
        in.unit = a.format == 4 ? 4 : (a.format == 2 || a.format == 3 ? 2 : 0);
    };
    add_numbers(layout.position, 0, false, 0);
    add_numbers(layout.normal, 1, true, format.normal_offset());
    for (unsigned c = 0; c < 2; ++c) {
        const auto& a = layout.colors[c];
        if (a.mode == AttributeMode::none) continue;
        auto& in = add(a, Input::color, 2 + c, format.color_offset(c));
        in.element_bytes = static_cast<std::uint32_t>(color_size[a.format]);
    }
    for (unsigned t = 0; t < 8; ++t) add_numbers(layout.texcoords[t], 4 + t, false, format.texcoord_offset(t));

    const auto vertex_start = overwrite ? 0 : vertices.size();
    vertices.resize(vertex_start + std::size_t{count} * format.stride);
    auto restore = [&](VertexError error, const char* message) {
        vertices.resize(vertex_start);
        return fail(error, message);
    };
    disabled.clear();
    if (!overwrite && !spans && count && count == draw.vertex_count && input_count == 3 && layout.stride == 6 &&
        format.stride == 32 && !format.matrices &&
        gather_float_records(inputs[0], inputs[1], inputs[2], draw, vertices.data() + vertex_start, bounds)) {
        result.vertices = count;
        return result;
    }
    if (spans) *spans = known_spans ? *known_spans : StreamArraySpans{};
    Arrays arrays{memory, spans, {}};
    const auto latches = format.matrices ? stream_matrix_latches(state) : std::array<std::uint32_t, 3>{};
    const bool sentinel_possible = indexed(layout.position) && !known_disabled;
    const unsigned sentinel = layout.position.mode == AttributeMode::index8 ? 255 : 65535;
    if (format.matrices || sentinel_possible) {
        for (std::size_t i = 0; i < count; ++i) {
            auto* out = vertices.data() + vertex_start + i * format.stride;
            const auto* cursor = draw.vertices.data + i * layout.stride;
            if (format.matrices) {
                std::array<std::uint32_t, 3> words{};
                for (unsigned m = 0; m < 9; ++m) {
                    const std::uint32_t row =
                        layout.matrix_indices[m] ? (*cursor++ & 63u) : ((latches[m / 3] >> ((m % 3) * 8)) & 255u);
                    words[m / 3] |= row << ((m % 3) * 8);
                }
                words[0] |= std::uint32_t{transform_normal_row(words[0] & 63u)} << 24;
                std::memcpy(out + format.matrix_offset(), words.data(), 12);
            }
            if (sentinel_possible) {
                const unsigned position = layout.position.mode == AttributeMode::index8 ? cursor[0] : be16(cursor);
                if (position == sentinel) {
                    if (disabled.empty()) disabled.resize(count);
                    disabled[i] = 1;
                    std::memset(out, 0, format.matrices ? format.matrix_offset() : format.stride);
                }
            }
        }
    }
    if (bounds) *bounds = {{INFINITY, INFINITY, INFINITY, -INFINITY, -INFINITY, -INFINITY}};
    // Every column passes over the same records, so a block has to stay in the L1 cache.
    constexpr std::uint32_t block = 128;
    const auto& mask = known_disabled ? *known_disabled : disabled;
    for (std::uint32_t first = 0; first < count; first += block) {
        for (unsigned k = 0; k < input_count; ++k) {
            const auto& in = inputs[k];
            if (!(columns & (1u << in.array))) continue;
            const bool bounded = known_spans && known_spans->arrays[in.array].end > known_spans->arrays[in.array].first;
            const bool apart = moving && in.array < 2;
            const std::size_t out_stride = apart ? format.moving_stride() : format.stride;
            const Column column{in,
                                draw.vertices.data + std::size_t{first} * layout.stride,
                                layout.stride,
                                (apart ? moving : vertices.data() + vertex_start) + first * out_stride,
                                out_stride,
                                std::min(block, count - first),
                                mask.empty() ? nullptr : mask.data() + first,
                                arrays,
                                bounded,
                                in.array == 0 ? bounds : nullptr};
            if (!column_function(in)(column))
                return restore(VertexError::memory_read, in.kind == Input::color
                                                             ? "GX indexed color unavailable"
                                                             : "GX indexed vertex data unavailable");
        }
    }
    result.vertices = count;
    return result;
}
}

StreamResult append_stream_vertices(const State& state, const Draw& draw, MemoryReader& memory,
                                    const StreamFormat& format, std::vector<std::uint8_t>& vertices,
                                    std::vector<std::uint32_t>& indices, std::uint32_t first_index,
                                    StreamArraySpans* spans, std::array<float, 6>* bounds) {
    StreamResult result;
    auto fail = [&](VertexError error, const char* message) {
        result.error = error;
        result.message = message;
        return result;
    };
    const PrimitiveRun single{draw.primitive, draw.vertex_count, 0};
    const PrimitiveRun* runs = draw.merged() ? draw.runs : &single;
    const std::size_t run_count = draw.merged() ? draw.run_count : 1;
    std::size_t index_count = 0;
    for (std::size_t r = 0; r < run_count; ++r) {
        const auto primitive = runs[r].primitive;
        Topology topology;
        std::size_t count = 0;
        if (primitive == 0xa8 || primitive == 0xb0 || primitive == 0xb8) {
            result.topology = primitive == 0xb8 ? Topology::points : Topology::lines;
            return fail(VertexError::unsupported_layout, "stream renderer admits triangle primitives only");
        }
        if (primitive != 0x80 && primitive != 0x90 && primitive != 0x98 && primitive != 0xa0)
            return fail(VertexError::invalid_primitive, "unsupported GX primitive opcode");
        if (!primitive_size(primitive, runs[r].vertex_count, topology, count))
            return fail(VertexError::partial_primitive, "GX draw has an incomplete primitive");
        index_count += count;
    }
    Draw flat = draw;
    thread_local std::vector<std::uint8_t> gathered;
    if (draw.merged()) {
        const auto stride = draw.layout.stride;
        const auto total = draw.total_vertices();
        gathered.resize(std::size_t{total} * stride);
        std::size_t at = 0;
        for (std::size_t r = 0; r < run_count; ++r) {
            const std::size_t bytes = std::size_t{runs[r].vertex_count} * stride;
            if (runs[r].offset > draw.vertices.size || bytes > draw.vertices.size - runs[r].offset)
                return fail(VertexError::invalid_primitive, "GX merged draw run exceeds its vertices");
            std::memcpy(gathered.data() + at, draw.vertices.data + runs[r].offset, bytes);
            at += bytes;
        }
        flat.vertex_count = static_cast<std::uint16_t>(total);
        flat.vertices = {gathered.data(), gathered.size()};
        flat.runs = nullptr;
        flat.run_count = 0;
    }
    const auto vertex_start = vertices.size();
    const auto index_start = indices.size();
    std::vector<std::uint8_t> disabled;
    result = convert_records(state, flat, memory, format, vertices, spans, disabled, 0xfff, false, nullptr, nullptr,
                             bounds, draw.total_vertices());
    if (!result) return result;
    auto restore = [&](VertexError error, const char* message) {
        vertices.resize(vertex_start);
        indices.resize(index_start);
        return fail(error, message);
    };
    const auto triangles = [&](auto&& emit) {
        std::size_t base = 0;
        for (std::size_t r = 0; r < run_count; ++r) {
            const std::size_t n = runs[r].vertex_count, b = base;
            switch (runs[r].primitive) {
            case 0x80:
                for (std::size_t i = 0; i + 4 <= n; i += 4) {
                    emit(b + i, b + i + 1, b + i + 2);
                    emit(b + i, b + i + 2, b + i + 3);
                }
                if (n % 4 == 3) emit(b + n - 3, b + n - 2, b + n - 1);
                break;
            case 0x90:
                for (std::size_t i = 0; i < n; i += 3) emit(b + i, b + i + 1, b + i + 2);
                break;
            case 0x98:
                for (std::size_t i = 2; i < n; ++i) {
                    if (i % 2 == 0) emit(b + i - 2, b + i - 1, b + i);
                    else emit(b + i - 2, b + i, b + i - 1);
                }
                break;
            case 0xa0:
                for (std::size_t i = 2; i < n; ++i) emit(b, b + i - 1, b + i);
                break;
            }
            base += n;
        }
    };
    bool partial = false;
    if (disabled.empty()) {
        indices.resize(index_start + index_count);
        auto* out = indices.data() + index_start;
        triangles([&](std::size_t a, std::size_t b, std::size_t c) {
            out[0] = first_index + static_cast<std::uint32_t>(a);
            out[1] = first_index + static_cast<std::uint32_t>(b);
            out[2] = first_index + static_cast<std::uint32_t>(c);
            out += 3;
        });
    } else {
        indices.reserve(index_start + index_count);
        triangles([&](std::size_t a, std::size_t b, std::size_t c) {
            const unsigned off = unsigned(disabled[a]) + disabled[b] + disabled[c];
            if (off) {
                partial |= off != 3;
                return;
            }
            indices.push_back(first_index + static_cast<std::uint32_t>(a));
            indices.push_back(first_index + static_cast<std::uint32_t>(b));
            indices.push_back(first_index + static_cast<std::uint32_t>(c));
        });
    }
    if (partial)
        return restore(VertexError::partially_disabled_primitive,
                       "GX partially disabled primitive has undefined behavior");
    result.vertices = flat.vertex_count;
    result.indices = static_cast<std::uint32_t>(indices.size() - index_start);
    return result;
}

StreamResult append_stream_records(const State& state, const Draw& draw, MemoryReader& memory,
                                   const StreamFormat& format, std::vector<std::uint8_t>& vertices) {
    StreamResult result;
    if (draw.merged() || (draw.primitive != 0xa8 && draw.primitive != 0xb0 && draw.primitive != 0xb8)) {
        result.error = VertexError::invalid_primitive;
        result.message = "stream records are for GX lines and points";
        return result;
    }
    result.topology = draw.primitive == 0xb8 ? Topology::points : Topology::lines;
    if (draw.primitive == 0xa8 && draw.vertex_count % 2) {
        result.error = VertexError::partial_primitive;
        result.message = "GX line list has an odd vertex count";
        return result;
    }
    const auto start = vertices.size();
    std::vector<std::uint8_t> disabled;
    const auto topology = result.topology;
    result = convert_records(state, draw, memory, format, vertices, nullptr, disabled);
    result.topology = topology;
    if (result && !disabled.empty()) {
        vertices.resize(start);
        result.error = VertexError::partially_disabled_primitive;
        result.message = "GX records with index-disabled vertices are not supported";
        result.vertices = 0;
    }
    return result;
}

std::size_t StreamGeometry::bytes() const {
    std::size_t size = sizeof(*this) + vertices_.capacity() + moving_.capacity() + flattened_.capacity() +
                       disabled_.capacity() + indices_.capacity() * sizeof(std::uint32_t);
    for (const auto& array : arrays_) size += array.bytes.capacity();
    return size;
}

const std::vector<std::uint8_t>& StreamGeometry::vertices() {
    if (behind_ && result_.vertices) {
        const std::size_t stride = vertices_.size() / result_.vertices, part = moving_.size() / result_.vertices;
        for (std::size_t i = 0; i < result_.vertices; ++i)
            std::memcpy(vertices_.data() + i * stride, moving_.data() + i * part, part);
        behind_ = false;
    }
    return vertices_;
}

std::string StreamGeometry::describe_sources(const State& state, MemoryReader& memory) const {
    std::string text = "updates=" + std::to_string(updates_) + " changed=" + std::to_string(changed_) + "\n";
    char line[512];
    for (unsigned i = 0; i < arrays_.size(); ++i) {
        const auto& a = arrays_[i];
        if (a.span.first == a.span.end) continue;
        const auto base = state.cp(static_cast<std::uint8_t>(0xa0 + i));
        const auto view = memory.array_view(base);
        std::size_t first = SIZE_MAX, last = 0;
        std::uint64_t generation = 0;
        if (view.bytes.data && a.span.end <= view.bytes.size) {
            generation = memory.range_generation(view, base + a.span.first, a.span.end - a.span.first);
            for (std::size_t k = 0; k < a.bytes.size(); ++k)
                if (view.bytes.data[a.span.first + k] != a.bytes[k]) {
                    if (first == SIZE_MAX) first = k;
                    last = k;
                }
        }
        std::snprintf(
            line, sizeof line,
            "  array %u base=%08x snapbase=%08x stride=%u span=[%zu,%zu) volatile=%d snapgen=%llu nowgen=%llu diff=%s",
            i, base, a.base, a.stride, a.span.first, a.span.end, int(a.volatile_data), (unsigned long long)a.generation,
            (unsigned long long)generation, first == SIZE_MAX ? "none" : "yes");
        text += line;
        if (first != SIZE_MAX) {
            std::snprintf(line, sizeof line, " bytes[%zu..%zu] (span off %zu) snap=", first, last,
                          a.span.first + first);
            text += line;
            for (std::size_t k = first; k < std::min(first + 16, a.bytes.size()); ++k) {
                std::snprintf(line, 8, "%02x", a.bytes[k]);
                text += line;
            }
            text += " now=";
            for (std::size_t k = first; k < std::min(first + 16, a.bytes.size()); ++k) {
                std::snprintf(line, 8, "%02x", view.bytes.data[a.span.first + k]);
                text += line;
            }
        }
        text += "\n";
    }
    return text;
}

bool StreamGeometry::settled() const {
    for (const auto& array : arrays_)
        if (array.untrusted) return false;
    return true;
}

StreamResult StreamGeometry::update(const State& state, const Draw& draw, MemoryReader& memory,
                                    const StreamFormat& format, UnreportedWrites* unreported) {
    const bool full = (++updates_ & 63) == 0;
    Draw flat = draw;
    if (valid_) {
        flat.vertex_count = static_cast<std::uint16_t>(result_.vertices);
        flat.vertices = {flattened_.data(), flattened_.size()};
        flat.runs = nullptr;
        flat.run_count = 0;
    }
    changed_ = valid_ ? 0 : 0xfff;
    StreamArraySpans known_spans;
    if (valid_)
        for (unsigned i = 0; i < arrays_.size(); ++i) {
            auto& old = arrays_[i];
            if (old.span.first == old.span.end) continue;
            if (old.untrusted) {
                changed_ |= 1u << i;
                continue;
            }
            const auto base = state.cp(static_cast<std::uint8_t>(0xa0 + i));
            const auto stride = state.cp(static_cast<std::uint8_t>(0xb0 + i)) & 255;
            const auto view = memory.array_view(base);
            const bool encoding =
                view.host_order == old.span.host_order && (view.host_order || view.native_unit == old.span.native_unit);
            if (stride != old.stride || !view.bytes.data || old.span.end > view.bytes.size || !encoding) {
                changed_ |= 1u << i;
                continue;
            }
            known_spans.arrays[i] = old.span;
            const auto generation = memory.range_generation(view, base + old.span.first, old.span.end - old.span.first);
            if (!full && !old.volatile_data && base == old.base && generation && generation == old.generation) continue;
            if (std::memcmp(view.bytes.data + old.span.first, old.bytes.data(), old.bytes.size())) {
                if (base == old.base && generation == old.generation) {
                    old.volatile_data = true;
                    if (generation && unreported)
                        unreported->note(WriteCheck::array, base + old.span.first, old.span.end - old.span.first);
                }
                changed_ |= 1u << i;
            } else {
                old.base = base;
                old.generation = generation;
            }
        }
    // Another thread may write the array meanwhile. Copied first, the snapshot is never newer than the vertices.
    struct Before {
        std::uint64_t generation = 0;
        bool read = false;
    };
    std::array<Before, 12> before;
    for (unsigned i = 0; i < arrays_.size(); ++i) {
        auto& old = arrays_[i];
        if (!(changed_ & (1u << i)) || old.span.first == old.span.end) continue;
        const auto base = state.cp(static_cast<std::uint8_t>(0xa0 + i));
        const auto view = memory.array_view(base);
        if (!view.bytes.data || old.span.end > view.bytes.size) continue;
        before[i].generation = memory.range_generation(view, base + old.span.first, old.span.end - old.span.first);
        old.bytes.assign(view.bytes.data + old.span.first, view.bytes.data + old.span.end);
        before[i].read = true;
    }
    StreamArraySpans spans;
    if (!valid_) {
        vertices_.clear();
        indices_.clear();
        behind_ = false;
        result_ = append_stream_vertices(state, draw, memory, format, vertices_, indices_, 0, &spans, &bounds_);
        if (result_) {
            flattened_.clear();
            std::unordered_map<std::string, std::uint32_t> tuples;
            std::vector<std::uint32_t> remap;
            const PrimitiveRun single{draw.primitive, draw.vertex_count, 0};
            const auto* runs = draw.merged() ? draw.runs : &single;
            const unsigned count = draw.merged() ? draw.run_count : 1;
            for (unsigned r = 0; r < count; ++r)
                for (unsigned v = 0; v < runs[r].vertex_count; ++v) {
                    const auto* fifo = draw.vertices.data + runs[r].offset + v * draw.layout.stride;
                    const auto next = static_cast<std::uint32_t>(tuples.size());
                    auto inserted =
                        tuples.emplace(std::string(reinterpret_cast<const char*>(fifo), draw.layout.stride), next);
                    if (inserted.second) {
                        flattened_.insert(flattened_.end(), fifo, fifo + draw.layout.stride);
                        std::memmove(vertices_.data() + std::size_t{next} * format.stride,
                                     vertices_.data() + remap.size() * format.stride, format.stride);
                    }
                    remap.push_back(inserted.first->second);
                }
            vertices_.resize(tuples.size() * format.stride);
            const std::size_t part = format.moving_stride();
            moving_.resize(tuples.size() * part);
            for (std::size_t i = 0; i < tuples.size(); ++i)
                std::memcpy(moving_.data() + i * part, vertices_.data() + i * format.stride, part);
            for (auto& index : indices_) index = remap[index];
            result_.vertices = static_cast<std::uint32_t>(tuples.size());
            disabled_.assign(result_.vertices, 1);
            for (auto index : indices_) disabled_[index] = 0;
            if (std::none_of(disabled_.begin(), disabled_.end(), [](auto disabled) { return disabled != 0; }))
                disabled_.clear();
        }
    } else if (changed_ || format.matrices) {
        std::vector<std::uint8_t> disabled;
        const auto result =
            convert_records(state, flat, memory, format, vertices_, &spans, disabled, changed_, true, &known_spans,
                            &disabled_, changed_ & 1 ? &bounds_ : nullptr, result_.vertices, moving_.data());
        behind_ |= (changed_ & 3) != 0;
        if (!result) result_ = result;
    }
    valid_ = bool(result_) && spans.viewed;
    if (!result_) return result_;
    for (unsigned i = 0; i < arrays_.size(); ++i)
        if (changed_ & (1u << i)) {
            auto& out = arrays_[i];
            const auto previous = out.span;
            out.span = spans.arrays[i];
            out.untrusted = false;
            if (out.span.first == out.span.end) {
                out.bytes.clear();
                continue;
            }
            out.base = state.cp(static_cast<std::uint8_t>(0xa0 + i));
            out.stride = state.cp(static_cast<std::uint8_t>(0xb0 + i)) & 255;
            const auto view = memory.array_view(out.base);
            if (!view.bytes.data || out.span.end > view.bytes.size) {
                valid_ = false;
                continue;
            }
            out.generation = memory.range_generation(view, out.base + out.span.first, out.span.end - out.span.first);
            // Bytes equal before and after are the ones converted. Without a copy from before, a tracked array relies on
            // its generation and an untracked one is converted again.
            const bool same_range = before[i].read && previous.first == out.span.first && previous.end == out.span.end;
            if (same_range && !std::memcmp(view.bytes.data + out.span.first, out.bytes.data(), out.bytes.size())) {
                out.generation = before[i].generation;
                continue;
            }
            out.bytes.assign(view.bytes.data + out.span.first, view.bytes.data + out.span.end);
            if (same_range || !out.generation) out.untrusted = true;
        }
    return result_;
}

} // namespace starlet::gx
