#include "memory_mirror.hpp"

#include <atomic>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

using aurora::starlet_backend::MemoryMirror;

namespace {
void check(bool value, const char* what) { if (!value) throw std::runtime_error(what); }

std::uint64_t hash(const void* data, std::size_t size) {
    std::uint64_t h = size;
    for (std::size_t i = 0; i < size; ++i) h = (h ^ static_cast<const std::uint8_t*>(data)[i]) * 0x100000001b3ull;
    return h;
}

struct Memory {
    std::vector<std::uint8_t> bytes = std::vector<std::uint8_t>(1 << 16);
    std::uint64_t stamp = 0;
    bool mapped = true;
    MemoryMirror mirror{hash};

    void drain() {
        mirror.compare([this](const void*, std::size_t) { return mapped ? std::optional(stamp) : std::nullopt; });
        mirror.commit();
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
    const auto drain = [&](std::size_t size) { m.mirror.use_array(0, &m.bytes[0], size); m.drain(); };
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
    check(m.read(0, 256)[100] == 2 && m.read(0, 256)[200] == 1, "a shorter use of a hashed range is compared");
    m.bytes[100] = 3;
    drain(256);
    check(m.read(0, 256)[100] == 3, "and the whole range after it");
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
    check(m.read(0, 128)[10] == 3 && m.read(0, 128)[90] == 7 && m.generation(0, 128) != before,
          "a shorter use keeps the rest");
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
    m.bytes[5] = 9;
    ++m.stamp;
    m.mirror.use_texture(0, &m.bytes[0], 4096);
    m.drain();
    check(m.read(0, 4096)[5] == 9, "a reported write is seen at the next drain");
    check(m.unreported() == 0, "and not counted as unreported");
    m.bytes[6] = 9;
    for (unsigned i = 0; i < 16; ++i) { m.mirror.use_texture(0, &m.bytes[0], 4096); m.drain(); }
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
                found = uses > 1 && uses < 18 && m.read(0, 64)[8] == 1;
            }
            check(found, "found within a period of uses");
        }
    }
}

void a_texture_used_again_is_compared() {
    Memory m;
    m.mirror.use_texture(0, &m.bytes[0], 64);
    m.drain();
    for (unsigned i = 0; i < 16; ++i) { m.mirror.use_texture(0, &m.bytes[4096], 64); m.drain(); }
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
                if (!range || range->data[i] != static_cast<std::uint8_t>(frame)) { failed = true; break; }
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
        a_copy_destination_is_not_read();
        versions_advance_the_generation();
        the_decoder_overlaps_the_next_comparison();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
