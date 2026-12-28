#pragma once

#include "memory_mirror.hpp"

#include "starlet/gx/decoder.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace aurora::starlet_backend {

// Gives host pointers the 32-bit GX addresses Starlet's decoder works in. The game's MEM1 arena maps linearly below
// window_base; other ranges get window addresses when the stream names them. Addresses keep their pointer's alignment
// modulo 32.
class HostMemory final : public starlet::gx::MemoryReader {
public:
    HostMemory(const void* arena, std::size_t arena_size);

    // 0 for null or when no address space is left. aligned: 32-byte aligned even for a misaligned pointer, as texture and
    // TLUT registers need.
    std::uint32_t address(const void* pointer, std::size_t size, bool aligned = false);
    // An EFB copy's destination. Aurora keeps each copy as a texture named by its destination pointer, so copies get
    // private addresses and storage and never write game memory. replaced: a range given up because the copy outgrew
    // it.
    struct CopyTarget {
        std::uint32_t address = 0;
        std::size_t size = 0;
        std::uint8_t* storage = nullptr;
        std::uint32_t replaced = 0;
        std::size_t replaced_size = 0;
    };
    CopyTarget copy_target(const void* pointer, std::size_t size);
    // The pointer names game memory again. The storage stays for queued draws and the next copy to it.
    void drop_copy(const void* pointer);
    // Of a vertex or matrix array, for array_view(). 0 as address(). host_order is Aurora's `le` flag.
    std::uint32_t array_address(const void* pointer, std::size_t size, bool host_order);
    // Between feeds. With a mirror a feed reads the game's memory from it and may run beside the game, and note_write only
    // stamps. Null reads the memory itself again.
    void set_mirror(MemoryMirror* mirror);
    // The pointer itself or its mirrored bytes. What the mirror lacks is read in place, beside the game: check
    // mirror_miss() after the feed and stop using the mirror.
    const std::uint8_t* readable(const void* pointer, std::size_t size) const;
    starlet::gx::ByteView mirror_miss() const { return mirror_miss_; }
    // The game must wait for the feed.
    void verify_mirror(bool on) { verify_ = on; }
    // The bridge wrote this texture map's tiles into its own buffer, which no mirror holds.
    void note_tiles(unsigned map, const void* pointer, std::size_t size);
    // Before decoding a drained FIFO buffer. The game does not run during a feed, so host-order arrays, whose writes
    // nobody reports, are hashed once per feed.
    void begin_feed() {
        ++feed_;
        fifo_sources_.clear();
        fifo_source_ = 0;
    }
    // During a feed: [fifo, fifo + size) holds the arena bytes at source, copied at this write stamp.
    void note_fifo_source(const std::uint8_t* fifo, std::size_t size, const void* source, std::uint64_t stamp);
    bool in_arena(const void* pointer, std::size_t size) const;
    // Any thread. Between equal stamps of a range no write was reported.
    std::uint64_t stamp(const void* pointer, std::size_t size) const;
    // By source and stamp, for bytes note_fifo_source() covers.
    SourceIdentity source_identity(const void* bytes, std::size_t size) override;
    // Any thread: the game stored or flushed this range. Advances the generation of the big-endian arrays and loaded
    // textures in it.
    void note_write(const void* pointer, std::size_t size);
    // version: the texture object's data version (GXInitTexObjData). The generation advances when it changes or the range
    // grows.
    void note_texture(const void* pointer, std::size_t size, std::uint32_t version);
    // Zero makes Starlet hash the texture.
    std::uint64_t source_generation(const void* pointer) override;
    // The pool is reused every frame, so its textures keep no generation.
    void set_snapshot_pool(const std::uint8_t* pool, std::size_t size) {
        pool_ = pool;
        pool_size_ = size;
    }
    // Null when the address is unmapped.
    std::uint8_t* pointer(std::uint32_t address, std::size_t size) const;
    // snapshot holds the bytes a texture load found at source, before earlier copies in the stream ran.
    void note_snapshot(const void* snapshot, const void* source);
    // After decoding the frame that recorded them.
    void forget_snapshots();
    // The copy at a snapshot's source, if one has run by now.
    const void* texture_source(const void* pointer);
    // A feed might run out of addresses for new memory.
    bool window_nearly_full() const { return next_ - window_start() > (copies_start_ - window_start()) / 4 * 3; }
    // Between feeds. Frees every address outside the arena except the copies' and the region's. Registers that hold one
    // must be written again.
    void reset_window();
    // Gives the range linear addresses, so pointers inside it need no registering. Call once, before any address() call
    // names it.
    void map_region(const std::uint8_t* data, std::size_t size);
    bool copy_destination(const void* pointer) const { return find_copy(pointer) != nullptr; }
    // 0 when no copy has this destination. Also finds a copy keyed by null.
    std::uint32_t copy_address(const void* pointer) const;
    // Results cached under one epoch stay valid.
    std::uint64_t epoch() const { return epoch_; }

    bool copy(std::uint32_t address, std::uint8_t* destination, std::size_t size) override;
    starlet::gx::ByteView view(std::uint32_t address, std::size_t size) override;
    // All counters behind the generations only grow, so their sum identifies the memory's state. A mirror changes only
    // between feeds.
    std::uint64_t write_epoch() override {
        const auto blocks = mirror() ? 0 : block_clock_.load(std::memory_order_relaxed);
        return blocks + writes_.load(std::memory_order_relaxed) + epoch_ + feed_;
    }
    starlet::gx::MemoryArrayView array_view(std::uint32_t address) override;

private:
    struct Range {
        const std::uint8_t* data;
        std::size_t size;
    };
    struct Array {
        std::size_t size;
        bool host_order;
        const std::uint8_t* data;
        std::uint64_t generation;
        std::uint64_t digest = 0, feed = 0; // digest: a host-order array's content hash. feed: when it was taken.
    };
    void set_array(std::uint32_t address, std::size_t size, bool host_order);
    MemoryMirror* mirror() const { return mirror_.load(std::memory_order_relaxed); }
    bool in_region(const std::uint8_t* p) const { return region_ && p >= region_ && p < region_ + region_size_; }
    bool mirrored(const std::uint8_t* p) const {
        return !in_region(p) && std::find(tiles_.begin(), tiles_.end(), p) == tiles_.end();
    }
    // owned: a copy's storage.
    std::uint8_t* game_pointer(std::uint32_t address, std::size_t size, bool& owned) const;
    void advance_generations(const std::uint8_t* begin, std::size_t size);
    void verify(const char* what, const std::uint8_t* memory, const std::uint8_t* mirrored, std::size_t size) const;
    // Larger host-order arrays keep generation zero.
    static constexpr std::size_t max_digest_bytes = 8 << 20;
    // The arena starts at arena_base because a null GX address must read nothing. A 256 MiB MEM1 fits below window_base.
    // GX texture registers hold 29-bit addresses, hence window_end.
    static constexpr std::uint32_t arena_base = 0x1000, window_base = 0x10002000, window_end = 0x20000000;
    const std::uint8_t* arena_;
    std::size_t arena_size_;
    std::uint32_t arena_bias_;
    std::atomic<MemoryMirror*> mirror_{nullptr};
    mutable starlet::gx::ByteView mirror_miss_;
    bool verify_ = false;
    std::array<const std::uint8_t*, 8> tiles_{};
    // Named memory takes addresses upwards, copies downwards from the end.
    std::uint32_t next_ = window_base, copies_start_ = window_end;
    const std::uint8_t* region_ = nullptr;
    std::size_t region_size_ = 0;
    std::uint32_t region_address_ = 0;
    std::map<std::uint32_t, Range> window_;                // By GX address.
    std::unordered_map<const void*, std::uint32_t> named_; // Window address by pointer.
    std::unordered_map<std::uint32_t, Array> arrays_;
    std::map<const std::uint8_t*, std::uint32_t> arrays_by_pointer_; // Big-endian arrays.
    std::size_t largest_array_ = 0;
    struct TextureRange {
        std::size_t size = 0;
        std::uint32_t version = 0;
        std::uint64_t generation = 0;
    };
    std::map<const std::uint8_t*, TextureRange> textures_; // By data pointer.
    // source_generation takes no lock outside this span of the pointers in textures_.
    std::atomic<std::uintptr_t> texture_low_{UINTPTR_MAX}, texture_high_{0};
    std::size_t largest_texture_ = 0;
    const std::uint8_t* pool_ = nullptr;
    std::size_t pool_size_ = 0;
    std::unordered_map<const void*, const void*> snapshots_; // Source by snapshot.
    std::atomic<std::uint64_t> writes_{1};
    // Write stamps of the arena in blocks of 1 << block_bits bytes.
    static constexpr unsigned block_bits = 10;
    std::unique_ptr<std::atomic<std::uint64_t>[]> block_stamps_;
    std::atomic<std::uint64_t> block_clock_{0};
    struct FifoSource {
        const std::uint8_t* fifo;
        std::size_t size;
        const std::uint8_t* source;
        std::uint64_t stamp;
    };
    std::vector<FifoSource> fifo_sources_; // In FIFO order.
    std::size_t fifo_source_ = 0;
    struct ArraySlot {
        const void* pointer = nullptr;
        std::size_t size = 0;
        std::uint64_t epoch = 0;
        std::uint32_t address = 0;
        bool host_order = false;
    };
    struct ViewSlot {
        std::uint32_t address = 0;
        std::uint64_t epoch = 0;
        starlet::gx::MemoryArrayView view;
        // In a mirror, valid until epoch_ or the mirror's layout changes.
        const std::uint8_t* source = nullptr;
        const MemoryMirror::Range* range = nullptr;
        std::size_t offset = 0;
        std::uint64_t memory_epoch = 0, layout = 0;
    };
    static constexpr unsigned slot_bits = 12;
    static std::size_t slot_of(std::uint64_t key) { return key * 0x9e3779b97f4a7c15u >> (64 - slot_bits); }
    starlet::gx::MemoryArrayView find_array_view(std::uint32_t address, ViewSlot& slot);
    std::array<ArraySlot, 1 << slot_bits> array_slots_{};
    std::array<ViewSlot, 1 << slot_bits> view_slots_{};
    std::uint64_t epoch_ = 1;
    std::uint64_t feed_ = 1;
    std::mutex mutex_;
    struct CopyStorage {
        std::uint32_t address = 0;
        std::size_t size = 0;
        std::unique_ptr<std::uint8_t[]> bytes; // 32 bytes of slack for alignment.
        bool dropped = false;
        std::uint8_t* data() const;
    };
    const CopyStorage* find_copy(const void* pointer) const;
    std::uint32_t reserve(std::size_t size);
    std::uint32_t window_start() const {
        return region_ ? region_address_ + static_cast<std::uint32_t>(region_size_) : window_base;
    }
    std::unordered_map<const void*, CopyStorage> copy_targets_; // By destination pointer.
    std::map<std::uint32_t, const CopyStorage*> copy_addresses_;
};

} // namespace aurora::starlet_backend
