#include "memory_mirror.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

using aurora::starlet_backend::MemoryMirror;

namespace {
void check(bool value, const char* what) {
    if (!value) throw std::runtime_error(what);
}

std::uint64_t hash(const void* data, std::size_t size) {
    std::uint64_t h = size;
    for (std::size_t i = 0; i < size; ++i) h = (h ^ static_cast<const std::uint8_t*>(data)[i]) * 0x100000001b3ull;
    return h;
}

struct Memory {
    static constexpr std::size_t block = 1024;
    std::vector<std::uint8_t> bytes = std::vector<std::uint8_t>(1 << 16);
    std::vector<std::uint64_t> stamps = std::vector<std::uint64_t>((1 << 16) / block);
    std::uint64_t clock = 0;
    bool mapped = true;
    MemoryMirror mirror{hash};

    // As HostMemory: the newest write to the blocks of the range.
    std::optional<std::uint64_t> stamp(const void* data, std::size_t size) const {
        if (!mapped) return std::nullopt;
        const auto at = static_cast<std::size_t>(static_cast<const std::uint8_t*>(data) - bytes.data());
        std::uint64_t latest = 0;
        for (auto b = at / block; b <= (at + size - 1) / block; ++b) latest = std::max(latest, stamps[b]);
        return latest;
    }
    void write(std::size_t at, std::uint8_t value) {
        bytes[at] = value;
        stamps[at / block] = ++clock;
    }
    void drain() {
        mirror.compare([this](const void* data, std::size_t size) { return stamp(data, size); });
        mirror.commit();
    }
    void texture(std::size_t at, std::size_t size) { mirror.use_texture(0, &bytes[at], size); }
    void use_once(std::size_t size, std::size_t at = 0) {
        texture(at, size);
        drain();
        texture(32768, 64);
        drain();
    }
    const MemoryMirror::Range* find(std::size_t at, std::size_t size, std::size_t& offset) {
        return mirror.find(bytes.data() + at, size, offset);
    }
    const std::uint8_t* read(std::size_t at, std::size_t size) {
        std::size_t offset = 0;
        const auto* range = find(at, size, offset);
        return range ? range->data + offset : nullptr;
    }
    std::uint64_t unreported() const { return mirror.unreported.total(starlet::gx::WriteCheck::texture); }
    std::uint64_t generation(std::size_t at, std::size_t size) {
        std::size_t offset = 0;
        const auto* range = find(at, size, offset);
        return range ? range->generation : 0;
    }
};

void the_decoder_sees_the_memory_of_the_drain() {
    Memory m;
    m.bytes[100] = 1;
    m.mirror.use_array(0, &m.bytes[96], 64);
    m.drain();
    m.bytes[100] = 2;
    const auto* seen = m.read(96, 64);
    check(seen && seen[4] == 1, "a write after the drain is not seen");
    check((reinterpret_cast<std::uintptr_t>(seen) ^ reinterpret_cast<std::uintptr_t>(&m.bytes[96])) % 64 == 0,
          "the mirror keeps the alignment");
    const auto first = m.generation(96, 64);
    m.mirror.use_array(0, &m.bytes[96], 64);
    m.drain();
    check(m.read(96, 64)[4] == 2 && m.generation(96, 64) != first, "the next drain that uses an array finds the write");
    const auto second = m.generation(96, 64);
    check(m.mirror.generation(m.read(96, 64)) == second, "the mirrored pointer names the generation");
    m.mirror.use_array(0, &m.bytes[96], 64);
    m.drain();
    check(m.generation(96, 64) == second, "unchanged bytes keep their generation");
}

void a_range_outside_the_uses_is_not_found() {
    Memory m;
    m.mirror.use_array(0, &m.bytes[0], 64);
    m.mirror.use_array(1, &m.bytes[256], 1024);
    m.mirror.use_array(2, &m.bytes[512], 32);
    m.drain();
    check(!m.read(64, 16) && !m.read(48, 32), "bytes past a range are not found");
    check(m.read(600, 64) == m.read(256, 1024) + 344, "a range is found past a smaller one inside it");
}

void hashed_ranges_follow_every_write() {
    Memory m;
    const auto drain = [&](std::size_t size) {
        m.mirror.use_array(0, &m.bytes[0], size);
        m.drain();
    };
    drain(256);
    drain(256);
    drain(256);
    const auto first = m.generation(0, 256);
    m.bytes[200] = 1;
    drain(256);
    check(m.read(0, 256)[200] == 1 && m.generation(0, 256) != first, "a write to a hashed range is found");
    drain(256);
    m.bytes[100] = 2;
    drain(128);
    check(m.read(0, 256) && m.read(0, 256)[100] == 2, "a draw before a shorter use may read the longer one");
    m.bytes[100] = 4;
    drain(128);
    check(m.read(0, 128)[100] == 4 && !m.read(0, 256),
          "a shorter use of a hashed range is compared, the rest not found");
    m.bytes[100] = 3;
    drain(256);
    check(m.read(0, 256)[100] == 3 && m.read(0, 256)[200] == 1, "and the whole range after it");
}

void ranges_grow() {
    Memory m;
    m.bytes[90] = 7;
    m.mirror.use_array(0, &m.bytes[0], 64);
    m.drain();
    m.mirror.use_array(0, &m.bytes[0], 128);
    m.drain();
    check(m.read(0, 128) && m.read(0, 128)[90] == 7, "a longer use grows the range");
    const auto before = m.generation(0, 128);
    m.bytes[10] = 3;
    m.mirror.use_array(0, &m.bytes[0], 32);
    m.drain();
    check(m.read(0, 32)[10] == 3 && m.generation(0, 32) != before, "a shorter use updates its part");
    m.mirror.use_array(0, &m.bytes[0], 128);
    m.drain();
    check(m.read(0, 128)[10] == 3 && m.read(0, 128)[90] == 7, "and keeps the rest");
}

void textures_follow_reported_writes() {
    Memory m;
    m.mirror.use_texture(0, &m.bytes[0], 4096);
    m.drain();
    const auto compared = m.mirror.compared_bytes;
    m.mirror.use_texture(0, &m.bytes[0], 4096);
    m.drain();
    m.mirror.use_texture(0, &m.bytes[0], 4096);
    m.drain();
    check(m.mirror.compared_bytes - compared <= 4096, "an unwritten texture is rarely compared");
    m.write(5, 9);
    m.mirror.use_texture(0, &m.bytes[0], 4096);
    m.drain();
    check(m.read(0, 4096)[5] == 9, "a reported write is seen at the next drain");
    check(m.unreported() == 0, "and not counted as unreported");
    m.bytes[6] = 9;
    for (unsigned i = 0; i < 16; ++i) {
        m.mirror.use_texture(0, &m.bytes[0], 4096);
        m.drain();
    }
    check(m.read(0, 4096)[6] == 9, "an unreported write is found within a period");
    check(m.unreported() == 1, "and counted");
    m.bytes[7] = 9;
    m.mirror.use_texture(0, &m.bytes[0], 4096);
    m.drain();
    check(m.read(0, 4096)[7] == 9, "a texture seen changing unreported is compared at every drain");
}

void an_unreported_write_is_found_whichever_drains_use_the_texture() {
    // Games drain several times per frame, and a texture may be used in only one of the drains.
    for (unsigned every = 1; every <= 16; ++every) {
        for (unsigned first = 0; first < every; ++first) {
            Memory m;
            bool found = false;
            for (unsigned drain = 0, uses = 0; drain < 33 * every && !found; ++drain) {
                if (drain % every == first) {
                    m.mirror.use_texture(0, &m.bytes[0], 64);
                    if (uses++ == 1) m.bytes[8] = 1;
                } else {
                    m.mirror.use_texture(0, &m.bytes[4096], 64);
                }
                m.drain();
                found = uses > 1 && uses < 18 && m.read(0, 64) && m.read(0, 64)[8] == 1;
            }
            check(found, "found within a period of uses");
        }
    }
}

void a_texture_used_again_is_compared() {
    Memory m;
    m.mirror.use_texture(0, &m.bytes[0], 64);
    m.drain();
    for (unsigned i = 0; i < 16; ++i) {
        m.mirror.use_texture(0, &m.bytes[4096], 64);
        m.drain();
    }
    m.bytes[8] = 1;
    m.mirror.use_texture(0, &m.bytes[0], 64);
    m.drain();
    check(m.read(0, 64)[8] == 1, "memory loaded while no command named it is seen at once");
}

void a_binding_outlives_its_frame() {
    Memory m;
    m.mirror.use_array(3, &m.bytes[0], 64);
    m.drain();
    m.bytes[1] = 4;
    m.drain();
    check(m.read(0, 64)[1] == 4, "an array bound in an earlier frame stays current");
    m.mapped = false;
    m.bytes[1] = 5;
    m.drain();
    check(m.read(0, 64)[1] == 4, "outside the arena it is not read again");
    for (unsigned i = 0; i < 3000; ++i) m.drain();
    check(m.read(0, 64), "and stays while it is bound");
}

void a_short_use_does_not_hide_a_write_to_the_rest() {
    Memory m;
    for (unsigned i = 0; i < 3; ++i) {
        m.texture(0, 4096);
        m.drain();
    }
    m.use_once(4096);
    m.write(3000, 1);
    m.write(10, 1);
    m.use_once(1024);
    m.texture(0, 4096);
    m.drain();
    check(m.read(0, 4096)[3000] == 1 && m.read(0, 4096)[10] == 1, "the next whole use finds the write");
    check(m.unreported() == 0, "as a reported one");
}

void short_uses_do_not_put_off_the_check_of_the_rest() {
    // The address decides which drain checks the range.
    for (std::size_t at = 0; at < 16 * 32; at += 32) {
        Memory m;
        m.use_once(8192, at);
        m.bytes[at + 8000] = 5;
        unsigned pairs = 0;
        for (bool found = false; !found && pairs < 64; ++pairs) {
            m.use_once(1024, at);
            m.texture(at, 8192);
            m.drain();
            found = m.read(at, 8192)[8000] == 5;
            m.texture(32768, 64);
            m.drain();
        }
        check(pairs <= 5, "an unreported write to the rest is found within a period");
        check(m.unreported() == 1, "and counted");
    }
}

void short_uses_alone_are_rarely_compared() {
    Memory m;
    m.use_once(8192);
    m.write(10, 1);
    const auto compared = m.mirror.compared_bytes;
    for (unsigned i = 0; i < 64; ++i) {
        m.texture(0, 1024);
        m.drain();
    }
    check(m.read(0, 1024)[10] == 1, "the write is found");
    check(m.mirror.compared_bytes - compared <= 6 * 1024, "and later uses follow the reports again");
}

void a_drain_without_draws_leaves_out_vertex_arrays() {
    Memory m;
    const auto drain = [&m](bool draws) {
        m.mirror.compare([&m](const void* data, std::size_t size) { return m.stamp(data, size); }, draws);
        m.mirror.commit();
    };
    m.mirror.use_array(0, &m.bytes[0], 256);
    m.mirror.use_array(12, &m.bytes[4096], 256);
    m.texture(8192, 256);
    drain(true);
    for (const std::size_t at : {0, 4096, 8192}) m.write(at, 7);
    drain(false);
    check(!m.read(0, 256), "vertex arrays are left out");
    check(m.read(4096, 256) && m.read(4096, 256)[0] == 7, "matrix arrays are read");
    check(m.read(8192, 256) && m.read(8192, 256)[0] == 7, "textures are read");
    drain(true);
    check(m.read(0, 256) && m.read(0, 256)[0] == 7, "the next drain with draws reads the bound arrays");
}

void a_binding_replaced_after_a_draw_is_compared() {
    const std::function<void(Memory&, std::size_t)> binds[] = {
        [](Memory& m, std::size_t at) { m.mirror.use_array(0, &m.bytes[at], 4096); },
        [](Memory& m, std::size_t at) { m.mirror.use_texture(0, &m.bytes[at], 4096); }};
    for (const auto& bind : binds) {
        Memory m;
        bind(m, 0);
        m.drain();
        m.write(0, 9);
        bind(m, 8192);
        m.drain();
        check(m.read(0, 4096) && m.read(0, 4096)[0] == 9, "a draw before the new binding reads the drain's bytes");
        m.drain();
        check(!m.read(0, 4096), "the drain after it does not name the old binding");
    }
}

void memory_the_drain_does_not_name_is_not_found() {
    Memory m;
    m.mirror.use_palette(&m.bytes[0], 512);
    m.drain();
    check(m.read(0, 512), "found in the drain that names it");
    m.write(0, 7);
    m.drain();
    check(!m.read(0, 512), "not in the next");
    m.mirror.use_palette(&m.bytes[0], 512);
    m.drain();
    check(m.read(0, 512) && m.read(0, 512)[0] == 7, "found again when named again");
}

void a_copy_destination_is_not_read() {
    Memory m;
    auto* key = reinterpret_cast<const void*>(std::uintptr_t{1});
    m.mirror.use_copy_destination(key);
    m.mirror.use_copy_destination(&m.bytes[1024]);
    m.mapped = false;
    m.mirror.use_texture(0, key, 304 * 224 * 4);
    m.mirror.use_texture(1, &m.bytes[1024], 256);
    m.drain();
    check(!m.read(1024, 256) && m.mirror.copied_bytes == 0, "a texture named by a copy is not mirrored");
    check(m.mirror.copy_destination(key) && !m.mirror.copy_destination(&m.bytes[0]), "copies are told from memory");
}

void versions_advance_the_generation() {
    Memory m;
    m.mirror.use_texture(0, &m.bytes[0], 64);
    m.drain();
    std::size_t offset = 0;
    auto* range = m.mirror.find(&m.bytes[0], 64, offset);
    m.mirror.set_version(*range, 1);
    const auto generation = range->generation;
    m.mirror.set_version(*range, 1);
    check(range->generation == generation, "a version counts once");
    m.mirror.set_version(*range, 2);
    check(range->generation != generation, "a new version advances the generation");
}

// Run with a thread sanitizer: the comparison overlaps the decoder, the commit does not.
void the_decoder_overlaps_the_next_comparison() {
    Memory m;
    std::atomic<unsigned> posted{0}, decoded{0};
    std::atomic<bool> failed{false};
    constexpr unsigned frames = 2000;
    std::thread decoder([&] {
        for (unsigned frame = 1; frame <= frames; ++frame) {
            while (posted.load(std::memory_order_acquire) < frame) std::this_thread::yield();
            std::size_t offset = 0;
            auto* range = m.mirror.find(&m.bytes[0], 256, offset);
            for (unsigned i = 0; !range || i < 256; ++i)
                if (!range || range->data[i] != static_cast<std::uint8_t>(frame)) {
                    failed = true;
                    break;
                }
            if (range) m.mirror.set_version(*range, frame / 8);
            decoded.store(frame, std::memory_order_release);
        }
    });
    for (unsigned frame = 1; frame <= frames; ++frame) {
        std::memset(&m.bytes[0], static_cast<int>(frame & 255), 256);
        m.mirror.use_array(0, &m.bytes[0], 256);
        m.mirror.use_array(1, &m.bytes[1024 + frame % 512], 64);
        m.mirror.compare([](const void*, std::size_t) { return std::optional<std::uint64_t>(0); });
        while (decoded.load(std::memory_order_acquire) < frame - 1) std::this_thread::yield();
        m.mirror.commit();
        posted.store(frame, std::memory_order_release);
    }
    decoder.join();
    check(!failed, "each frame reads its own bytes");
}
} // namespace

int main() {
    try {
        the_decoder_sees_the_memory_of_the_drain();
        a_range_outside_the_uses_is_not_found();
        hashed_ranges_follow_every_write();
        ranges_grow();
        textures_follow_reported_writes();
        an_unreported_write_is_found_whichever_drains_use_the_texture();
        a_texture_used_again_is_compared();
        a_binding_outlives_its_frame();
        a_short_use_does_not_hide_a_write_to_the_rest();
        short_uses_do_not_put_off_the_check_of_the_rest();
        short_uses_alone_are_rarely_compared();
        a_binding_replaced_after_a_draw_is_compared();
        a_drain_without_draws_leaves_out_vertex_arrays();
        memory_the_drain_does_not_name_is_not_found();
        a_copy_destination_is_not_read();
        versions_advance_the_generation();
        the_decoder_overlaps_the_next_comparison();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
