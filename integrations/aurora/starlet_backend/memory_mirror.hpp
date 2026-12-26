#pragma once

#include <starlet/gx/unreported_writes.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace aurora::starlet_backend {

// The game memory a drained FIFO names, as it was at the drain, for a decoder that runs beside the game. The game
// thread records what its commands name (use_*). At the drain it calls compare(), beside the decoder, then commit()
// while the decoder is idle.
class MemoryMirror {
public:
  // The write stamp of a range of the game's arena. Nothing for memory outside it, which can be unmapped once no
  // command names it.
  using Stamp = std::function<std::optional<std::uint64_t>(const void*, std::size_t)>;
  using Hash = std::uint64_t (*)(const void*, std::size_t);

  explicit MemoryMirror(Hash hash) : hash_(hash) {}

  void use_array(unsigned slot, const void* data, std::size_t size) {
    bind(arrays_[slot % arrays_.size()], data, size, Kind::untracked);
  }
  void use_texture(unsigned map, const void* data, std::size_t size) {
    // An EFB copy's destination only names the copy: Dusklight copies to address 1.
    bind(textures_[map % textures_.size()], copy_destination(data) ? nullptr : data, size, Kind::texture);
  }
  void use_palette(const void* data, std::size_t size) { use(data, size, Kind::untracked); }

  void use_copy_destination(const void* data) { copy_destinations_.insert(data); }
  bool copy_destination(const void* data) const { return copy_destinations_.count(data) != 0; }

  void compare(const Stamp& stamp);
  void commit();

  struct Range {
    std::size_t size = 0;
    const std::uint8_t* data = nullptr;
    // Changes with the bytes.
    std::uint64_t generation = 0;
    std::uint32_t version = 0; // Decoder's: the texture object's data version.

  private:
    friend class MemoryMirror;
    // One takes the next contents while the decoder reads the other.
    std::array<std::unique_ptr<std::uint8_t[]>, 2> storage;
    std::size_t capacity = 0;
    unsigned front = 0;
    std::optional<std::uint64_t> stamp;
    // Of the first hashed bytes, set once a comparison found them unchanged. Hashing reads half as much memory as
    // comparing.
    std::uint64_t hash = 0;
    std::size_t hashed = 0;
    std::uint64_t used = 0, checked = 0;
    // Changed without a reported write: every drain compares it.
    bool unreported = false;
  };
  // Decoder: the range holding [data, data + size) of game memory, which starts offset bytes before it. Null when no
  // command named it.
  Range* find(const void* data, std::size_t size, std::size_t& offset);
  // Decoder: zero unless the bytes start a mirrored range.
  std::uint64_t generation(const void* mirrored) const;
  // Decoder: ranges from find() stay valid until this advances.
  std::uint64_t layout() const { return layout_; }
  // Decoder: a new version means new bytes, so the generation advances.
  void set_version(Range& range, std::uint32_t version);
  // Decoder.
  void renew_generations();

  // Game thread.
  std::uint64_t compared_bytes = 0, copied_bytes = 0;
  // Textures that changed while in use, by host address. The decoder may have read the old bytes for up to check_period
  // drains.
  starlet::gx::UnreportedWrites unreported;

private:
  enum class Kind : std::uint8_t { texture, untracked };
  // Textures are compared when a write was reported, every check_period drains, and when used again after as many
  // without a use. Other ranges are compared at every drain that uses them.
  static constexpr std::uint64_t check_period = 16, idle_drains = 1024;
  struct Use {
    std::size_t size;
    Kind kind;
  };
  struct Binding {
    const void* data = nullptr;
    std::size_t size = 0;
    std::uint64_t drain = 0;
  };
  struct Change {
    const std::uint8_t* source;
    Range* range;
    std::size_t size;
    std::unique_ptr<std::uint8_t[]> storage; // Set when the range grows or is new.
  };

  static constexpr std::size_t alignment = 64;
  // Keeps the source's alignment, which the decoder and GX addresses depend on.
  static std::uint8_t* place(std::uint8_t* storage, const std::uint8_t* source) {
    const auto want = reinterpret_cast<std::uintptr_t>(source) % alignment;
    const auto have = reinterpret_cast<std::uintptr_t>(storage) % alignment;
    return storage + (want + alignment - have) % alignment;
  }
  static std::unique_ptr<std::uint8_t[]> allocate(std::size_t size) {
    return std::unique_ptr<std::uint8_t[]>(new std::uint8_t[size + alignment]);
  }
  void use(const void* data, std::size_t size, Kind kind);
  void bind(Binding& binding, const void* data, std::size_t size, Kind kind);
  void compare(const std::uint8_t* source, const Use& use, const Stamp& stamp);
  bool same(Range& range, const std::uint8_t* source, std::size_t size) const;
  void drop_idle_ranges();

  // Generations start far above HostMemory's own, which take over when the mirror is given up.
  Hash hash_;
  std::uint64_t layout_ = 1, drain_ = 1, generations_ = std::uint64_t{1} << 62;
  std::array<Binding, 16> arrays_{};
  std::array<Binding, 8> textures_{};
  std::unordered_set<const void*> copy_destinations_;
  std::unordered_map<const std::uint8_t*, Use> uses_;
  std::map<const std::uint8_t*, Range> ranges_;
  std::size_t largest_ = 0;
  std::map<const std::uint8_t*, Range> added_;
  std::vector<Change> changes_;
  std::unordered_map<const std::uint8_t*, const Range*> by_data_;
};

inline void MemoryMirror::use(const void* data, std::size_t size, Kind kind) {
  if (!data || !size) {
    return;
  }
  const auto [at, added] = uses_.try_emplace(static_cast<const std::uint8_t*>(data), Use{size, kind});
  if (!added) {
    at->second.size = std::max(at->second.size, size);
    at->second.kind = std::max(at->second.kind, kind);
  }
}

inline void MemoryMirror::bind(Binding& binding, const void* data, std::size_t size, Kind kind) {
  if (binding.data == data && binding.size == size && binding.drain == drain_) {
    return;
  }
  binding = {data, size, drain_};
  use(data, size, kind);
}

inline void MemoryMirror::compare(const Stamp& stamp) {
  // A draw may still read what an earlier frame bound.
  const auto keep = [&](const Binding& binding, Kind kind) {
    if (binding.data && binding.drain != drain_ && stamp(binding.data, binding.size)) {
      use(binding.data, binding.size, kind);
    }
  };
  for (const auto& binding : arrays_) keep(binding, Kind::untracked);
  for (const auto& binding : textures_) keep(binding, Kind::texture);
  ++drain_;
  for (const auto& [source, use] : uses_) {
    compare(source, use, stamp);
  }
  uses_.clear();
}

inline bool MemoryMirror::same(Range& range, const std::uint8_t* source, std::size_t size) const {
  if (range.hashed == size) {
    return hash_(source, size) == range.hash;
  }
  if (std::memcmp(range.data, source, size)) {
    return false;
  }
  range.hash = hash_(range.data, size);
  range.hashed = size;
  return true;
}

inline void MemoryMirror::compare(const std::uint8_t* source, const Use& use, const Stamp& stamp) {
  const auto found = ranges_.find(source);
  // Before the bytes are read, so that the next drain finds a write made meanwhile.
  const auto written = stamp(source, use.size);
  if (found == ranges_.end() || found->second.capacity < use.size) {
    auto& range = found == ranges_.end() ? added_[source] : found->second;
    range.stamp = written;
    range.hashed = 0;
    range.used = drain_;
    range.checked = drain_ - (reinterpret_cast<std::uintptr_t>(source) >> 5) % check_period; // Spreads the checks.
    auto storage = allocate(use.size);
    std::memcpy(place(storage.get(), source), source, use.size);
    copied_bytes += use.size;
    changes_.push_back({source, &range, use.size, std::move(storage)});
    return;
  }
  auto& range = found->second;
  const bool resumed = drain_ - std::exchange(range.used, drain_) >= check_period;
  const bool reported = !written || written != range.stamp;
  const bool grown = use.size > range.size;
  if (use.kind == Kind::texture && !reported && !range.unreported && !grown && !resumed &&
      drain_ - range.checked < check_period) {
    return;
  }
  range.stamp = written;
  range.checked = drain_;
  compared_bytes += use.size;
  if (!grown && same(range, source, use.size)) {
    return;
  }
  range.hashed = 0;
  if (use.kind == Kind::texture && !reported && !grown && !resumed) {
    range.unreported = true;
    unreported.note(starlet::gx::WriteCheck::texture, reinterpret_cast<std::uintptr_t>(source), use.size);
  }
  auto& back = range.storage[range.front ^ 1];
  if (!back) {
    back = allocate(range.capacity);
  }
  // The other buffer needs the whole range, also when this drain uses less of it.
  const auto size = std::max(use.size, range.size);
  auto* bytes = place(back.get(), source);
  std::memcpy(bytes, source, use.size);
  if (size > use.size) {
    std::memcpy(bytes + use.size, range.data + use.size, size - use.size);
  }
  copied_bytes += size;
  changes_.push_back({source, &range, size, nullptr});
}

inline void MemoryMirror::commit() {
  for (auto& change : changes_) {
    auto* range = change.range;
    if (const auto added = added_.find(change.source); added != added_.end()) {
      range = &ranges_.emplace(change.source, std::move(added->second)).first->second;
      added_.erase(added);
    }
    if (change.storage) {
      ++layout_;
      for (auto& storage : range->storage) {
        if (storage) by_data_.erase(place(storage.get(), change.source));
        storage.reset();
      }
      range->front = 0;
      range->storage[0] = std::move(change.storage);
      range->capacity = change.size;
      largest_ = std::max(largest_, change.size);
    } else {
      range->front ^= 1;
    }
    range->size = change.size;
    range->data = place(range->storage[range->front].get(), change.source);
    range->generation = ++generations_;
    by_data_[range->data] = range;
  }
  changes_.clear();
  if (drain_ % idle_drains == 0) {
    drop_idle_ranges();
  }
}

inline void MemoryMirror::drop_idle_ranges() {
  for (auto it = ranges_.begin(); it != ranges_.end();) {
    if (drain_ - it->second.used < idle_drains) {
      ++it;
      continue;
    }
    for (const auto& storage : it->second.storage) {
      if (storage) by_data_.erase(place(storage.get(), it->first));
    }
    it = ranges_.erase(it);
    ++layout_;
  }
}

inline MemoryMirror::Range* MemoryMirror::find(const void* data, std::size_t size, std::size_t& offset) {
  const auto* p = static_cast<const std::uint8_t*>(data);
  auto it = ranges_.upper_bound(p);
  while (it != ranges_.begin()) {
    --it;
    offset = static_cast<std::size_t>(p - it->first);
    if (offset >= largest_) {
      break;
    }
    if (offset <= it->second.size && size <= it->second.size - offset) {
      return &it->second;
    }
  }
  return nullptr;
}

inline std::uint64_t MemoryMirror::generation(const void* mirrored) const {
  const auto found = by_data_.find(static_cast<const std::uint8_t*>(mirrored));
  return found == by_data_.end() ? 0 : found->second->generation;
}

inline void MemoryMirror::renew_generations() {
  for (auto& [source, range] : ranges_) {
    range.generation = ++generations_;
  }
}

inline void MemoryMirror::set_version(Range& range, std::uint32_t version) {
  if (range.version != version) {
    range.version = version;
    range.generation = ++generations_;
  }
}

} // namespace aurora::starlet_backend
