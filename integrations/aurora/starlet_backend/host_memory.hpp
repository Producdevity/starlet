#pragma once

#include "starlet/gx/decoder.hpp"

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

// Gives host pointers the 32-bit GX addresses Starlet's decoder works in. The game's MEM1 arena
// maps linearly below window_base; other ranges get window addresses as the command stream names
// them. Every address keeps its pointer's alignment modulo 32.
class HostMemory final : public starlet::gx::MemoryReader {
public:
  HostMemory(const void* arena, std::size_t arena_size);

  // 0 for null or when no address space is left. aligned asks for a 32-byte aligned address, as
  // texture and TLUT registers hold them, even for a misaligned pointer.
  std::uint32_t address(const void* pointer, std::size_t size, bool aligned = false);
  // An EFB copy's destination. Aurora names each copy by its destination pointer and keeps it as a
  // texture of its own, so each gets private addresses and storage and never writes game memory.
  // replaced names a range given up because the copy outgrew it.
  struct CopyTarget {
    std::uint32_t address = 0;
    std::size_t size = 0;
    std::uint8_t* storage = nullptr;
    std::uint32_t replaced = 0;
    std::size_t replaced_size = 0;
  };
  CopyTarget copy_target(const void* pointer, std::size_t size);
  // host_order is Aurora's `le` flag.
  void set_array(std::uint32_t address, std::size_t size, bool host_order);
  // Call before decoding a drained FIFO buffer. The game does not run during a feed, so host-order
  // arrays, whose writes nobody reports, are hashed once per feed.
  void begin_feed() {
    ++feed_;
    fifo_sources_.clear();
  }
  // During a feed: [fifo, fifo + size) holds the arena bytes at source, copied when their write
  // stamp was stamp.
  void note_fifo_source(const std::uint8_t* fifo, std::size_t size, const void* source, std::uint64_t stamp);
  bool in_arena(const void* pointer, std::size_t size) const;
  // Any thread. Equal stamps of one arena range mean no write was reported in between.
  std::uint64_t stamp(const void* pointer, std::size_t size) const;
  // Names bytes that note_fifo_source() covers by their source and stamp.
  SourceIdentity source_identity(const void* bytes, std::size_t size) override;
  // Any thread: the game stored or flushed this range of its data cache. Advances the generation of
  // every big-endian array and loaded texture it touches.
  void note_write(const void* pointer, std::size_t size);
  // The generation advances when version, the texture object's data version (GXInitTexObjData),
  // changes or the range grows.
  void note_texture(const void* pointer, std::size_t size, std::uint32_t version);
  // Zero when no load names the pointer; Starlet then hashes the texture.
  std::uint64_t source_generation(const void* pointer) override;
  // The pool is reused every frame, so its textures keep no generation.
  void set_snapshot_pool(const std::uint8_t* pool, std::size_t size) { pool_ = pool; pool_size_ = size; }
  // Null when the address is unmapped.
  std::uint8_t* pointer(std::uint32_t address, std::size_t size) const;
  // snapshot holds the bytes a texture load found at source. The load is recorded before the copies
  // ahead of it in the stream have run.
  void note_snapshot(const void* snapshot, const void* source);
  // Once the frame that recorded them has been decoded.
  void forget_snapshots();
  // What a texture load of pointer reads: the copy at a snapshot's source, if one has run by now.
  const void* texture_source(const void* pointer);
  // Whether a feed might run out of addresses for memory it names first.
  bool window_nearly_full() const { return next_ - window_start() > (copies_start_ - window_start()) / 4 * 3; }
  // Between feeds. Frees every address outside the arena but the copies' and the region's; registers
  // that hold one must be written again.
  void reset_window();
  // Gives the range linear addresses, so pointers inside it need no registering. Once, before any
  // address() call names it.
  void map_region(const std::uint8_t* data, std::size_t size);
  bool copy_destination(const void* pointer) const { return copy_targets_.count(pointer) != 0; }
  // 0 when no copy has this destination. Unlike address(), this finds a copy keyed by null.
  std::uint32_t copy_address(const void* pointer) const;
  // Results cached under one epoch stay valid: it advances whenever an address or array description
  // could change.
  std::uint64_t epoch() const { return epoch_; }

  bool copy(std::uint32_t address, std::uint8_t* destination, std::size_t size) override;
  starlet::gx::ByteView view(std::uint32_t address, std::size_t size) override;
  // Every counter a generation derives from only grows, so their sum names the memory's state.
  std::uint64_t write_epoch() override {
    return block_clock_.load(std::memory_order_relaxed) + writes_.load(std::memory_order_relaxed) + epoch_ + feed_;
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
    std::uint64_t digest = 0, feed = 0; // Host-order content hash and the feed it was taken in.
  };
  // Host-order arrays larger than this keep generation zero.
  static constexpr std::size_t max_digest_bytes = 8 << 20;
  // A null or unset GX address must read nothing, so the arena starts at arena_base. A 256 MiB MEM1
  // fits below window_base; GX texture registers hold 29-bit addresses, hence window_end.
  static constexpr std::uint32_t arena_base = 0x1000, window_base = 0x10002000, window_end = 0x20000000;
  const std::uint8_t* arena_;
  std::size_t arena_size_;
  std::uint32_t arena_bias_;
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
  // The span of the pointers in textures_; source_generation takes no lock outside it.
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
  std::uint64_t epoch_ = 1;
  std::uint64_t feed_ = 1;
  std::mutex mutex_;
  struct CopyStorage {
    std::uint32_t address = 0;
    std::size_t size = 0;
    std::unique_ptr<std::uint8_t[]> bytes; // 32 bytes of slack for alignment.
    std::uint8_t* data() const;
  };
  std::uint32_t reserve(std::size_t size);
  std::uint32_t window_start() const { return region_ ? region_address_ + static_cast<std::uint32_t>(region_size_) : window_base; }
  std::unordered_map<const void*, CopyStorage> copy_targets_; // By destination pointer.
  std::map<std::uint32_t, const CopyStorage*> copy_addresses_;
};

} // namespace aurora::starlet_backend
