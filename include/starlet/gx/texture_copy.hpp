#pragma once

#include "starlet/gx/efb_clear.hpp"
#include <array>
#include <optional>
#include <utility>
#include <vector>

namespace starlet::gx {
struct TextureCopyRegisters {
    std::uint32_t source, size, stride, command;
    bool depth;
};
struct TextureCopy {
    EfbLayout efb;
    int x = 0, y = 0, width = 0, height = 0;
    unsigned format = 5;
    std::size_t stride = 0;
    bool rgba6 = false, half_scale = false, depth = false, luminance = false;
    // RGB weights of the rows above, at and below each source row; 64 is one. The clamp bits keep the
    // outer rows inside the copied rectangle.
    std::array<int, 3> filter{{0, 64, 0}};
    bool clamp_top = false, clamp_bottom = false;
    bool strip = false; // Wholly in the EFB rows below the frame; y still counts from the EFB top.
    bool split = false; // Starts in the frame and continues below it.
    bool filtered() const { return filter[0] || filter[1] != 64 || filter[2]; }
    int destination_width() const { return half_scale ? width / 2 : width; }
    int destination_height() const { return half_scale ? height / 2 : height; }
    std::optional<EfbClear> clear;
};
TextureCopy plan_texture_copy(const State&, TextureCopyRegisters, bool clear);
std::size_t texture_copy_bytes(const TextureCopy&);
// count tile rows of bytes each, stride apart. The copy does not write the bytes between them.
struct TextureCopyRows { std::size_t count = 0, bytes = 0, stride = 0; };
TextureCopyRows texture_copy_rows(const TextureCopy&);
// rgba: the copied rectangle, bottom row first. Writes GX tiles and leaves the bytes between tile rows.
void encode_texture_copy(const TextureCopy&, ByteView rgba, std::uint8_t*, std::size_t capacity);
// The first and last EFB rows the vertical filter reads, counted from the top.
std::pair<int, int> texture_copy_filter_rows(const TextureCopy&);
// rows: the copied columns of the EFB rows from first on, bottom row first, covering
// texture_copy_filter_rows. Returns encode_texture_copy's input.
std::vector<std::uint8_t> filter_texture_copy(const TextureCopy&, ByteView rows, int first);
// The GX texture format the copy is sampled as.
unsigned texture_copy_sample_format(const TextureCopy&);
struct TextureDescriptor;
// Whether d, at the copy's address, is the copy with more I8 rows of the same width below it. Those rows
// then come from memory and the copy needs no readback.
bool texture_copy_extends(const TextureCopy&, const TextureDescriptor& d, unsigned levels);
// RGBA8 of d's rows below the copy, top row first. tail starts texture_copy_bytes after the copy.
std::vector<std::uint8_t> decode_texture_copy_tail(const TextureCopy&, const TextureDescriptor& d, ByteView tail);
// Size of decode_texture_copy_tail's tail.
std::size_t texture_copy_tail_bytes(const TextureCopy&, const TextureDescriptor& d);
// The RGBA8 texels, top row first, that sampling encode_texture_copy's output gives; same input.
std::vector<std::uint8_t> decode_texture_copy(const TextureCopy&, ByteView rgba);
// Inverse of decode_texture_copy: writes the exact encode_texture_copy bytes.
void store_texture_copy(const TextureCopy&, ByteView decoded, std::uint8_t*, std::size_t capacity);
class TextureCopyBackend {
public:
    virtual ~TextureCopyBackend() = default;
    virtual void copy_texture(const TextureCopy&, std::uint8_t*, std::size_t capacity) = 0;
    // The last argument is the destination's GX address. A backend may keep the result on the GPU; it
    // must then make the bytes visible to later readers.
    virtual void copy_texture_resident(const TextureCopy& copy, std::uint8_t* destination, std::size_t capacity, std::uint32_t) {
        copy_texture(copy, destination, capacity);
    }
    // The range was unregistered: drop resident copies in it.
    virtual void release_resident(std::uint32_t, std::size_t) {}
};
} // namespace starlet::gx
