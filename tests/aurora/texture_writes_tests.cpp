#include "texture_writes.hpp"

#include <iostream>
#include <stdexcept>
#include <vector>

using aurora::starlet_backend::TextureWrites;

namespace {
void check(bool value, const char* what) {
    if (!value) throw std::runtime_error(what);
}

std::vector<std::uint8_t> texture(std::size_t size, std::uint8_t seed) {
    std::vector<std::uint8_t> bytes(size);
    for (std::size_t i = 0; i < size; ++i) bytes[i] = static_cast<std::uint8_t>(seed + i * 7);
    return bytes;
}
bool same(const void* a, const std::vector<std::uint8_t>& b) { return !std::memcmp(a, b.data(), b.size()); }

void unwritten_textures_are_read_in_place() {
    TextureWrites writes;
    auto data = texture(4096, 1);
    check(writes.load(data.data(), data.size(), false) == data.data(), "an unwritten texture is read where it is");
    check(writes.load(data.data(), data.size(), true) == data.data(),
          "a texture that already is a copy is read where it is");
    check(writes.copies == 0, "nothing is copied");
}

void written_textures_are_copied_once() {
    TextureWrites writes;
    auto data = texture(4096, 2);
    writes.note(data.data(), data.size());
    const auto* first = writes.load(data.data(), data.size(), false);
    check(first != data.data() && same(first, data), "a texture written this frame is copied");
    writes.end_frame();
    for (unsigned frame = 0; frame < 8; ++frame) {
        check(writes.load(data.data(), data.size(), false) == first, "later loads reuse the copy");
        writes.end_frame();
    }
    check(writes.copies == 1 && writes.hits == 8, "the texture was copied once");
}

void a_reported_write_replaces_the_copy() {
    TextureWrites writes;
    auto data = texture(4096, 3);
    writes.note(data.data(), data.size());
    const auto* first = writes.load(data.data(), data.size(), false);
    writes.end_frame();
    data[100] ^= 0x55;
    writes.note(data.data() + 96, 8);
    const auto* second = writes.load(data.data(), data.size(), false);
    check(second != first && same(second, data), "a reported write is read at the next load");
    check(same(first, texture(4096, 3)), "the earlier copy keeps the bytes of its load");
    auto before = data;
    data[7] ^= 0x11;
    writes.note(data.data() + 7, 1);
    check(same(second, before), "a copy keeps the bytes of its load");
    writes.end_frame();
    check(same(writes.load(data.data(), data.size(), false), data), "the next load sees the write");
}

void overlapping_frames_keep_their_copies_apart() {
    TextureWrites writes;
    writes.overlap_frames(true);
    // Too large for the kept copies, so each frame copies it.
    auto data = texture(TextureWrites::frame_bytes - 64, 5);
    auto filler = texture(TextureWrites::kept_bytes - 64, 6);
    writes.note(filler.data(), filler.size());
    writes.load(filler.data(), filler.size(), false);
    writes.note(data.data(), data.size());
    const auto* first = writes.load(data.data(), data.size(), false);
    check(first != data.data() && writes.in_pool(first) && writes.reset_pending(),
          "the texture is copied for one frame");
    const auto before = data;
    writes.end_frame();
    writes.note(filler.data(), filler.size());
    writes.load(filler.data(), filler.size(), false);
    data[9] ^= 0x55;
    writes.note(data.data(), data.size());
    const auto* second = writes.load(data.data(), data.size(), false);
    check(second != first && same(second, data) && same(first, before), "the next frame leaves the copy alone");
}

void an_unreported_write_is_found_by_the_comparison() {
    TextureWrites writes;
    auto data = texture(4096, 4);
    writes.note(data.data(), data.size());
    writes.load(data.data(), data.size(), false);
    writes.end_frame();
    check(writes.unreported.total(starlet::gx::WriteCheck::texture) == 0, "a reported write is not counted");
    data[2000] ^= 0x7f;
    bool seen = false;
    for (unsigned frame = 0; frame < 2 * TextureWrites::verify_period && !seen; ++frame) {
        seen = same(writes.load(data.data(), data.size(), false), data);
        writes.end_frame();
    }
    check(seen, "bytes changed without a report are read within one verification period");
    const auto found = writes.unreported.top(8);
    check(found.size() == 1 && found[0].address == reinterpret_cast<std::uintptr_t>(data.data()) &&
              found[0].bytes == 4096 && found[0].count == 1,
          "the unreported write is counted once, with its range");
}

void neighbours_do_not_replace_a_copy() {
    TextureWrites writes;
    auto data = texture(8192, 5);
    writes.note(data.data(), data.size());
    const auto* first = writes.load(data.data(), 4096, false);
    writes.end_frame();
    writes.note(data.data() + 4096, 64);
    check(writes.load(data.data(), 4096, false) == first, "a write beside the texture keeps its copy");
}

void textures_rewritten_every_frame_stop_being_kept() {
    TextureWrites writes;
    auto data = texture(4096, 6);
    for (unsigned frame = 0; frame < 12; ++frame) {
        data[frame] ^= 1;
        writes.note(data.data(), data.size());
        check(same(writes.load(data.data(), data.size(), false), data),
              "a texture rewritten every frame is read as written");
        writes.end_frame();
    }
    check(writes.copies == 12, "each rewrite is copied");
}

void a_texture_that_settles_is_kept_again() {
    TextureWrites writes;
    auto data = texture(4096, 7);
    for (unsigned frame = 0; frame < 12; ++frame) {
        data[frame] ^= 1;
        writes.note(data.data(), data.size());
        writes.load(data.data(), data.size(), false);
        writes.end_frame();
    }
    for (unsigned frame = 0; frame < TextureWrites::quiet_frames; ++frame) {
        check(same(writes.load(data.data(), data.size(), false), data), "a settled texture is read as written");
        writes.end_frame();
    }
    const auto copies = writes.copies;
    for (unsigned frame = 0; frame < 32; ++frame) {
        check(same(writes.load(data.data(), data.size(), false), data), "its kept copy has the same bytes");
        writes.end_frame();
    }
    check(writes.copies == copies, "a texture that is no longer rewritten is kept again");
}

void a_later_scene_at_the_same_address_is_kept() {
    TextureWrites writes;
    auto data = texture(4096, 8);
    for (unsigned scene = 0; scene < 8; ++scene) {
        const auto before = writes.copies;
        data[scene] ^= 1;
        writes.note(data.data(), data.size());
        for (unsigned frame = 0; frame < 300; ++frame) {
            if (frame == 2) writes.note(data.data(), data.size());
            check(same(writes.load(data.data(), data.size(), false), data), "each scene reads its own bytes");
            writes.end_frame();
        }
        check(writes.copies == before + 2, "each write is copied once, however many scenes came before");
    }
}

void two_sizes_at_one_address_do_not_fill_the_pool() {
    TextureWrites writes;
    auto data = texture(1 << 20, 9);
    writes.note(data.data(), data.size());
    for (unsigned frame = 0; frame < 300; ++frame) {
        for (const auto size : {data.size(), data.size() / 2})
            check(!std::memcmp(writes.load(data.data(), size, false), data.data(), size),
                  "both sizes read the texture's bytes");
        check(!writes.end_frame(), "the kept copies are not replaced for ever");
    }
    check(writes.hits >= 280, "one of them is kept");
}

void a_full_pool_falls_back_to_frame_copies() {
    TextureWrites writes;
    std::vector<std::vector<std::uint8_t>> textures;
    bool reset = false;
    for (unsigned i = 0; i < 40; ++i) {
        textures.push_back(texture(1 << 20, static_cast<std::uint8_t>(i)));
        writes.note(textures.back().data(), textures.back().size());
        const auto* copy = writes.load(textures.back().data(), textures.back().size(), false);
        check(copy == textures.back().data() || same(copy, textures.back()), "every load reads its own bytes");
        if (i % 4 == 3) {
            reset |= writes.end_frame();
        }
    }
    check(reset, "an exhausted pool drops its kept copies at a frame boundary");
    writes.end_frame();
    for (const auto& data : textures)
        check(same(writes.load(data.data(), data.size(), false), data), "loads after the reset read their own bytes");
}
}

int main() {
    try {
        unwritten_textures_are_read_in_place();
        written_textures_are_copied_once();
        a_reported_write_replaces_the_copy();
        overlapping_frames_keep_their_copies_apart();
        an_unreported_write_is_found_by_the_comparison();
        neighbours_do_not_replace_a_copy();
        textures_rewritten_every_frame_stop_being_kept();
        a_texture_that_settles_is_kept_again();
        a_later_scene_at_the_same_address_is_kept();
        two_sizes_at_one_address_do_not_fill_the_pool();
        a_full_pool_falls_back_to_frame_copies();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
    std::cout << "texture write tests passed\n";
    return 0;
}
