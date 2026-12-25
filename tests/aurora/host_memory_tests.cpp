#include "host_memory.hpp"

#include <iostream>
#include <stdexcept>
#include <vector>

using aurora::starlet_backend::HostMemory;

namespace {
void check(bool value, const char* what) { if (!value) throw std::runtime_error(what); }

constexpr std::size_t mib = 1 << 20;
const std::uint8_t* pointer(std::uintptr_t at) { return reinterpret_cast<const std::uint8_t*>(at); }

struct Fixture {
    alignas(32) std::uint8_t arena[64]{};
    HostMemory memory{arena, sizeof arena};
};

// Names memory that no test reads.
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
    check(seen == a.data() && f.memory.pointer(grown + 128, 32) == a.data() + 128, "the grown range reads its own bytes");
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
    check(f.memory.pointer(texture, 32) == misaligned && f.memory.pointer(array, 48) == misaligned, "both read the memory");
    check(f.memory.address(misaligned, 32) == texture, "one name is left");
}

void a_reused_address_is_not_taken_for_the_old_memory() {
    Fixture f;
    std::vector<std::uint8_t> bytes(64);
    f.memory.note_texture(bytes.data(), 64, 1);
    const auto before = f.memory.source_generation(bytes.data());
    f.memory.reset_window();
    check(before && f.memory.source_generation(bytes.data()) != before, "a texture's generation advances");
}

void a_load_recorded_before_the_first_copy_reads_the_copy() {
    Fixture f;
    const auto *target = pointer(4096), *snapshot = pointer(65536);
    f.memory.note_snapshot(snapshot, target);
    check(f.memory.texture_source(snapshot) == snapshot, "without a copy the snapshot is read");
    const auto copy = f.memory.copy_target(target, 4096);
    check(f.memory.texture_source(snapshot) == target, "the copy replaces the snapshot of its destination");
    check(f.memory.address(f.memory.texture_source(snapshot), 4096, true) == copy.address, "the load gets the copy's address");
    f.memory.note_snapshot(snapshot, pointer(8192));
    check(f.memory.texture_source(snapshot) == snapshot, "a reused snapshot forgets its last source");
    f.memory.note_snapshot(snapshot, target);
    f.memory.forget_snapshots();
    check(f.memory.texture_source(snapshot) == snapshot, "a decoded frame's snapshots are forgotten");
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
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
    std::cout << "host memory tests passed\n";
}
