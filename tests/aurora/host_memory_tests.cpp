#include "host_memory.hpp"
#include "memory_mirror.hpp"

#include <xxhash.h>

#include <iostream>
#include <optional>
#include <stdexcept>
#include <vector>

using aurora::starlet_backend::HostMemory;
using aurora::starlet_backend::MemoryMirror;

namespace {
void check(bool value, const char* what) {
    if (!value) throw std::runtime_error(what);
}

constexpr std::size_t mib = 1 << 20;
const std::uint8_t* pointer(std::uintptr_t at) { return reinterpret_cast<const std::uint8_t*>(at); }

struct Fixture {
    alignas(32) std::uint8_t arena[64]{};
    HostMemory memory{arena, sizeof arena};
};

// No test reads this memory.
void fill(HostMemory& memory, std::uintptr_t& next, std::size_t bytes) {
    for (std::size_t done = 0; done < bytes; done += mib, next += mib) {
        check(memory.address(pointer(next), mib) != 0, "address space is left within a feed");
    }
}

void addresses_never_run_out() {
    Fixture f;
    std::uintptr_t next = std::uintptr_t{1} << 40;
    unsigned resets = 0;
    for (unsigned feed = 0; feed < 100; ++feed) {
        f.memory.begin_feed();
        if (f.memory.window_nearly_full()) {
            f.memory.reset_window();
            ++resets;
        }
        fill(f.memory, next, 16 * mib);
    }
    check(resets > 0 && resets < 20, "the window is recycled now and then");
}

void copies_keep_their_addresses() {
    Fixture f;
    const auto copy = f.memory.copy_target(pointer(4096), 640 * 480 * 2);
    check(copy.address && !(copy.address & 31), "a copy has an aligned address");
    copy.storage[5] = 7;
    std::uintptr_t next = std::uintptr_t{1} << 40;
    fill(f.memory, next, 100 * mib);
    f.memory.reset_window();
    fill(f.memory, next, 100 * mib);
    check(f.memory.address(pointer(4096), 32) == copy.address, "a copy outlives the window");
    const auto* seen = f.memory.pointer(copy.address, 32);
    check(seen && seen[5] == 7, "no other memory took its addresses");
}

void a_range_that_grows_covers_no_other() {
    Fixture f;
    std::vector<std::uint8_t> a(256, 1), b(256, 2);
    const auto small = f.memory.address(a.data(), 32);
    const auto other = f.memory.address(b.data(), 256);
    const auto grown = f.memory.address(a.data(), 256);
    const auto* seen = f.memory.pointer(grown, 256);
    check(seen == a.data() && f.memory.pointer(grown + 128, 32) == a.data() + 128,
          "the grown range reads its own bytes");
    check(f.memory.pointer(other, 256) == b.data(), "its neighbour keeps its address");
    check(f.memory.pointer(small, 32) == a.data(), "the first address still reads it");
    check(f.memory.address(a.data(), 200) == grown, "a smaller use repeats the address");
}

void a_texture_where_an_array_was_gets_an_aligned_address() {
    Fixture f;
    alignas(32) std::uint8_t bytes[128]{};
    const auto* misaligned = bytes + 16;
    const auto array = f.memory.address(misaligned, 48);
    check((array & 31) == 16, "an array keeps its pointer's alignment");
    const auto epoch = f.memory.epoch();
    const auto texture = f.memory.address(misaligned, 32, true);
    check(texture && !(texture & 31), "a texture register can hold the address");
    check(f.memory.epoch() != epoch, "cached addresses of the memory are looked up again");
    check(f.memory.pointer(texture, 32) == misaligned && f.memory.pointer(array, 48) == misaligned,
          "both read the memory");
    check(f.memory.address(misaligned, 32) == texture, "one name is left");
}

void a_reused_address_is_not_taken_for_the_old_memory() {
    Fixture f;
    std::vector<std::uint8_t> bytes(64);
    f.memory.note_texture(bytes.data(), 64, 1);
    const auto before = f.memory.source_generation(bytes.data());
    f.memory.reset_window();
    check(before && f.memory.source_generation(bytes.data()) != before, "a texture's generation advances");

    MemoryMirror mirror([](const void* data, std::size_t size) { return std::uint64_t{XXH3_64bits(data, size)}; });
    mirror.use_texture(0, bytes.data(), 64);
    mirror.compare([](const void*, std::size_t) { return std::nullopt; });
    mirror.commit();
    f.memory.set_mirror(&mirror);
    const auto* mirrored = f.memory.readable(bytes.data(), 64);
    const auto first = f.memory.source_generation(mirrored);
    f.memory.reset_window();
    check(first && f.memory.source_generation(mirrored) != first, "so does a mirrored one's");
}

void an_array_view_follows_the_mirror() {
    Fixture f;
    std::vector<std::uint8_t> bytes(256, 1);
    MemoryMirror mirror([](const void* data, std::size_t size) { return std::uint64_t{XXH3_64bits(data, size)}; });
    f.memory.set_mirror(&mirror);
    const auto feed = [&](std::size_t used) {
        mirror.use_array(0, bytes.data(), used);
        mirror.compare([](const void*, std::size_t) { return std::nullopt; });
        mirror.commit();
        f.memory.begin_feed();
        const auto address = f.memory.array_address(bytes.data(), 64, false);
        return f.memory.array_view(address);
    };
    const auto first = feed(64);
    check(first.bytes.data != bytes.data() && first.bytes.size == 64 && first.bytes.data[0] == 1,
          "the view reads the mirror");
    check(feed(64).generation == first.generation, "unchanged bytes keep their generation");
    bytes[0] = 2;
    const auto changed = feed(64);
    check(changed.bytes.data[0] == 2 && changed.generation != first.generation, "a change reaches the view");
    bytes[0] = 3;
    const auto grown = feed(256);
    check(grown.bytes.data[0] == 3 && grown.bytes.size == 64 && grown.generation != changed.generation,
          "so does a new, larger copy");
    f.memory.set_mirror(nullptr);
    f.memory.begin_feed();
    const auto address = f.memory.array_address(bytes.data(), 64, false);
    check(f.memory.array_view(address).bytes.data == bytes.data(), "without the mirror it reads the memory itself");
}

void memory_the_mirror_lacks_is_reported() {
    Fixture f;
    std::vector<std::uint8_t> bytes(64, 1);
    MemoryMirror mirror([](const void* data, std::size_t size) { return std::uint64_t{XXH3_64bits(data, size)}; });
    f.memory.set_mirror(&mirror);
    alignas(32) std::uint8_t pool[64]{};
    f.memory.map_region(pool, sizeof pool);
    check(f.memory.readable(pool, 32) == pool && !f.memory.mirror_miss().data, "the pool is read in place");
    check(f.memory.readable(bytes.data(), 64) == bytes.data(), "other memory is still read");
    check(f.memory.mirror_miss().data == bytes.data() && f.memory.mirror_miss().size == 64, "and reported");
}

void an_empty_read_is_not_missing() {
    Fixture f;
    std::vector<std::uint8_t> bytes(64, 1);
    MemoryMirror mirror([](const void* data, std::size_t size) { return std::uint64_t{XXH3_64bits(data, size)}; });
    f.memory.set_mirror(&mirror);
    check(f.memory.readable(bytes.data(), 0) == bytes.data() && !f.memory.mirror_miss().data, "no byte is read");
}

void an_array_the_drain_does_not_name_is_reported() {
    Fixture f;
    std::vector<std::uint8_t> bytes(64, 1);
    MemoryMirror mirror([](const void* data, std::size_t size) { return std::uint64_t{XXH3_64bits(data, size)}; });
    f.memory.set_mirror(&mirror);
    const auto drain = [&] {
        mirror.compare([](const void*, std::size_t) { return std::optional<std::uint64_t>(0); });
        mirror.commit();
        f.memory.begin_feed();
        f.memory.array_view(f.memory.array_address(bytes.data(), 64, false));
        return f.memory.mirror_miss().data != nullptr;
    };
    mirror.use_array(0, bytes.data(), 64);
    check(!drain(), "a named array is mirrored");
    mirror.use_array(0, nullptr, 0);
    check(!drain(), "also in the drain that replaces its binding");
    check(drain(), "its cached view is not used after that");
}

void a_view_before_the_array_is_registered_is_not_kept() {
    Fixture f;
    f.memory.begin_feed();
    const auto address = f.memory.address(f.arena, 32);
    check(!f.memory.array_view(address).bytes.data, "an unregistered array has no bytes");
    f.memory.array_address(f.arena, 32, true);
    check(f.memory.array_view(address).bytes.data == f.arena, "registering it gives it some");
}

void a_load_recorded_before_the_first_copy_reads_the_copy() {
    Fixture f;
    const auto *target = pointer(4096), *snapshot = pointer(65536);
    f.memory.note_snapshot(snapshot, target);
    check(f.memory.texture_source(snapshot) == snapshot, "without a copy the snapshot is read");
    const auto copy = f.memory.copy_target(target, 4096);
    check(f.memory.texture_source(snapshot) == target, "the copy replaces the snapshot of its destination");
    check(f.memory.address(f.memory.texture_source(snapshot), 4096, true) == copy.address,
          "the load gets the copy's address");
    f.memory.note_snapshot(snapshot, pointer(8192));
    check(f.memory.texture_source(snapshot) == snapshot, "a reused snapshot forgets its last source");
    f.memory.note_snapshot(snapshot, target);
    f.memory.forget_snapshots();
    check(f.memory.texture_source(snapshot) == snapshot, "a decoded frame's snapshots are forgotten");
}
void a_texture_where_a_copy_was_still_reads_the_copy() {
    Fixture f;
    MemoryMirror mirror([](const void* data, std::size_t size) { return std::uint64_t{XXH3_64bits(data, size)}; });
    f.memory.set_mirror(&mirror);
    const auto drain = [&] {
        mirror.compare([](const void*, std::size_t) { return std::optional<std::uint64_t>(0); });
        mirror.commit();
        f.memory.begin_feed();
    };
    mirror.use_copy_destination(f.arena);
    drain();
    const auto copy = f.memory.copy_target(f.arena, 32);
    copy.storage[0] = 7;
    f.arena[0] = 9;
    mirror.use_texture(0, f.arena, 32);
    drain();
    const auto address = f.memory.address(f.arena, 32, true);
    check(address == copy.address && f.memory.pointer(address, 32)[0] == 7, "as in Aurora, the copy keeps the pointer");
    check(!f.memory.mirror_miss().data, "and no game memory is read");
}

void a_texture_where_a_copy_was_dropped_is_reported() {
    Fixture f;
    MemoryMirror mirror([](const void* data, std::size_t size) { return std::uint64_t{XXH3_64bits(data, size)}; });
    f.memory.set_mirror(&mirror);
    mirror.use_copy_destination(f.arena);
    mirror.use_texture(0, f.arena, 32);
    mirror.compare([](const void*, std::size_t) { return std::optional<std::uint64_t>(0); });
    mirror.commit();
    f.memory.begin_feed();
    check(f.memory.pointer(f.memory.address(f.arena, 32, true), 32) == f.arena, "the memory itself is read");
    check(f.memory.mirror_miss().data == f.arena, "and reported");
}

void a_texture_where_a_copy_was_destroyed_reads_the_memory() {
    Fixture f;
    MemoryMirror mirror([](const void* data, std::size_t size) { return std::uint64_t{XXH3_64bits(data, size)}; });
    const auto drain = [&] {
        mirror.compare([](const void*, std::size_t) { return std::optional<std::uint64_t>(0); });
        mirror.commit();
        f.memory.begin_feed();
    };
    for (const bool mirrored : {false, true}) {
        f.memory.set_mirror(mirrored ? &mirror : nullptr);
        mirror.use_copy_destination(f.arena);
        const auto copy = f.memory.copy_target(f.arena, 32);
        copy.storage[0] = 7;
        check(f.memory.address(f.arena, 32, true) == copy.address, "a new copy names the pointer again");
        const auto epoch = f.memory.epoch();
        f.arena[0] = 9;
        mirror.drop_copy_destination(f.arena);
        f.memory.drop_copy(f.arena);
        mirror.use_texture(0, f.arena, 32);
        drain();
        const auto address = f.memory.address(f.arena, 32, true);
        check(address != copy.address && f.memory.pointer(address, 32)[0] == 9, "the new texture's bytes are read");
        check(!f.memory.mirror_miss().data, "and mirrored");
        check(f.memory.epoch() != epoch && !f.memory.copy_destination(f.arena), "cached addresses are looked up again");
        check(f.memory.pointer(copy.address, 32)[0] == 7, "a queued draw still reads the copy");
        f.arena[0] = 0;
    }
}
} // namespace

int main() {
    try {
        addresses_never_run_out();
        copies_keep_their_addresses();
        a_range_that_grows_covers_no_other();
        a_texture_where_an_array_was_gets_an_aligned_address();
        a_reused_address_is_not_taken_for_the_old_memory();
        a_load_recorded_before_the_first_copy_reads_the_copy();
        an_array_view_follows_the_mirror();
        memory_the_mirror_lacks_is_reported();
        an_empty_read_is_not_missing();
        an_array_the_drain_does_not_name_is_reported();
        a_view_before_the_array_is_registered_is_not_kept();
        a_texture_where_a_copy_was_still_reads_the_copy();
        a_texture_where_a_copy_was_dropped_is_reported();
        a_texture_where_a_copy_was_destroyed_reads_the_memory();
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
    std::cout << "host memory tests passed\n";
}
