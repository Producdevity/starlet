#include "named_memory.hpp"

#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace aurora::starlet_backend;

namespace {
void check(bool value, const char* what) {
    if (!value) throw std::runtime_error(what);
}

struct List {
    std::vector<std::uint8_t> bytes;
    List& be(std::uint64_t value, unsigned size) {
        while (size--) bytes.push_back(size < 8 ? static_cast<std::uint8_t>(value >> (8 * size)) : 0);
        return *this;
    }
    List& array(unsigned slot, std::uint64_t data, std::uint32_t size) {
        return be(GX_AURORA, 1).be(GX_AURORA_LOAD_ARRAYBASE + slot, 2).be(data, 8).be(size, 4).be(1, 1);
    }
};

struct Named {
    std::string text;
    void array(unsigned slot, const void* data, std::size_t size) {
        text += "a" + std::to_string(slot) + ":" + number(data) + "+" + std::to_string(size) + " ";
    }
    void texture(unsigned map, const void* data, std::uint32_t width, std::uint32_t height, std::uint32_t format,
                 bool mips) {
        text += "t" + std::to_string(map) + ":" + number(data) + " " + std::to_string(width) + "x" +
                std::to_string(height) + "/" + std::to_string(format) + (mips ? "m " : " ");
    }
    void mipmaps(unsigned map, std::uint32_t width, std::uint32_t height, std::uint32_t format) {
        text += "m" + std::to_string(map) + ":" + std::to_string(width) + "x" + std::to_string(height) + "/" +
                std::to_string(format) + " ";
    }
    void palette(const void* data, std::size_t size) { text += "p" + number(data) + "+" + std::to_string(size) + " "; }
    static std::string number(const void* data) { return std::to_string(reinterpret_cast<std::uintptr_t>(data)); }
};

std::string named(const std::vector<std::uint8_t>& bytes) {
    Named result;
    // An exact allocation, so that a sanitizer finds a read past the list.
    const std::vector<std::uint8_t> list(bytes);
    visit_display_list(list.data(), list.size(), result);
    return result.text;
}

void state_commands_are_walked() {
    List list;
    list.be(0x08, 1).be(0x50, 1).be(0x1234, 4);        // CP
    list.be(0x10, 1).be(2, 2).be(0x1040, 2).be(0, 12); // XF, three words
    list.be(0x61, 1).be(0x28000000, 4);                // BP
    list.be(0x20, 1).be(0, 4).be(0, 1);                // Indexed XF, NOP
    list.array(0, 4096, 120).array(11, 8192, 64);
    list.be(GX_AURORA, 1)
        .be(GX_AURORA_LOAD_TEXOBJ, 2)
        .be(3, 1)
        .be(12288, 8)
        .be(64, 4)
        .be(32, 4)
        .be(14, 4)
        .be(1, 4)
        .be(1, 1)
        .be(7, 8);
    list.be(GX_AURORA, 1).be(GX_AURORA_LOAD_TLUT, 2).be(1, 1).be(16384, 8).be(2, 4).be(16, 2).be(7, 8);
    check(named(list.bytes) == "a0:4096+120 a11:8192+64 t3:12288 64x32/14m p16384+32 ", "every named range, in order");
}

void commands_without_memory_are_passed() {
    List list;
    list.be(0x48, 1).be(0x40, 1).be(4096, 8);
    list.be(GX_AURORA, 1).be(GX_AURORA_DEBUG_GROUP_PUSH, 2).be(2, 2).be(0x4142, 2);
    list.be(GX_AURORA, 1).be(GX_AURORA_DEBUG_MARKER_INSERT, 2).be(0, 2);
    list.be(GX_AURORA, 1).be(GX_AURORA_DEBUG_GROUP_POP, 2).array(0, 4096, 12);
    check(named(list.bytes) == "a0:4096+12 ", "cache, call and debug commands");
    for (std::size_t size = 0; size < list.bytes.size(); ++size) {
        check(named({list.bytes.begin(), list.bytes.begin() + static_cast<std::ptrdiff_t>(size)}).empty(), "cut short");
    }
}

#ifdef GX_AURORA_SET_TEX_IMG_PTR
void a_texture_image_pointer_takes_its_size_from_the_registers() {
    List list;
    list.be(0x61, 1).be(0x88000000 | 14 << 20 | 31 << 10 | 63, 4).be(0x61, 1).be(0xa1000040, 4);
    list.be(0x61, 1).be(0xa9000000 | 1 << 20 | 7 << 10 | 15, 4);
    list.be(GX_AURORA, 1).be(GX_AURORA_SET_TEX_IMG_PTR, 2).be(0, 1).be(4096, 8);
    list.be(GX_AURORA, 1).be(GX_AURORA_SET_TEX_IMG_PTR, 2).be(5, 1).be(8192, 8);
    list.be(GX_AURORA, 1).be(GX_AURORA_SET_TEX_IMG_PTR, 2).be(6, 1).be(12288, 8);
    check(named(list.bytes) == "t0:4096 64x32/14 t5:8192 16x8/1m ", "maps 0 and 5, not 6 without a size");
}
#endif

void registers_ask_for_mipmaps_of_a_bound_texture() {
    List list;
    list.be(0x61, 1).be(0x88000000 | 14 << 20 | 63 << 10 | 63, 4).be(0x61, 1).be(0x800000d0, 4);
    list.be(0x61, 1).be(0x89000000 | 14 << 20 | 31 << 10 | 31, 4).be(0x61, 1).be(0x81000090, 4);
    list.be(0x61, 1).be(0x820000d0, 4);
    check(named(list.bytes) == "m0:64x64/14 ", "map 0, not 1 without mipmaps or 2 without a size");
    list.be(0x90, 1).be(1, 2);
    check(named(list.bytes) == "m0:64x64/14 ", "before a draw");
}

void the_first_draw_ends_the_walk() {
    List list;
    list.array(0, 4096, 12).be(0x90, 1).be(1, 2).array(1, 8192, 12);
    check(named(list.bytes) == "a0:4096+12 ", "vertex data is not read as commands");
}

void a_cut_list_is_not_read_past_its_end() {
    List list;
    list.be(0x10, 1).be(15, 2).be(0x0000, 2).be(0, 60).be(0x10, 1).be(0, 1).array(2, 4096, 12);
    List arrays;
    arrays.array(1, 4096, 12).array(2, 8192, 12);
    for (std::size_t size = 0; size <= arrays.bytes.size(); ++size) {
        const auto got = named({arrays.bytes.begin(), arrays.bytes.begin() + static_cast<std::ptrdiff_t>(size)});
        const std::size_t whole = size / 16;
        check(got == (whole == 0 ? "" : whole == 1 ? "a1:4096+12 " : "a1:4096+12 a2:8192+12 "), "only whole commands");
    }
    for (std::size_t size = 0; size <= 67 && size <= list.bytes.size(); ++size) {
        check(named({list.bytes.begin(), list.bytes.begin() + static_cast<std::ptrdiff_t>(size)}).empty(),
              "a cut XF load");
    }
}

bool only_registers(const std::vector<std::uint8_t>& bytes, std::size_t size) {
    const std::vector<std::uint8_t> buffer(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(size));
    return registers_only(buffer.data(), buffer.size());
}

void register_writes_are_told_from_the_rest() {
    List state;
    state.be(0x08, 1).be(0x50, 1).be(0x1234, 4).be(0x10, 1).be(2, 2).be(0x1040, 2).be(0, 12);
    state.be(0, 1).be(0x61, 1).be(0x45000002, 4);
    const auto size = state.bytes.size();
    check(only_registers(state.bytes, size), "CP, XF, NOP and draw done");
    for (std::size_t cut = 0; cut < size; ++cut) {
        const bool whole = cut == 0 || cut == 6 || cut == 23 || cut == 24;
        check(only_registers(state.bytes, cut) == whole, "a command cut short");
    }
    const auto with = [&](auto&& add) {
        List list = state;
        add(list);
        return only_registers(list.bytes, list.bytes.size());
    };
    check(!with([](List& l) { l.be(0x61, 1).be(0x52004000, 4); }), "a copy");
    check(!with([](List& l) { l.be(0x61, 1).be(0x65000000, 4); }), "a palette load");
    check(!with([](List& l) { l.be(0x20, 1).be(0, 4); }), "an indexed XF load");
    check(!with([](List& l) { l.array(0, 4096, 12); }), "an array");
    check(!with([](List& l) { l.be(0x90, 1).be(0, 2); }), "a draw");
    check(!with([](List& l) { l.be(0x40, 1).be(0, 8); }), "a display list");
}
} // namespace

int main() {
    try {
        state_commands_are_walked();
        commands_without_memory_are_passed();
#ifdef GX_AURORA_SET_TEX_IMG_PTR
        a_texture_image_pointer_takes_its_size_from_the_registers();
#endif
        registers_ask_for_mipmaps_of_a_bound_texture();
        the_first_draw_ends_the_walk();
        a_cut_list_is_not_read_past_its_end();
        register_writes_are_told_from_the_rest();
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
    std::cout << "named memory tests passed\n";
}
