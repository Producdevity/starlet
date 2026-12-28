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

// The game memory a drained FIFO names, as it was at the drain. compare() may run beside the decoder, commit() may not.
class MemoryMirror {
public:
    // The write stamp of a range of the game's arena. Nothing for memory outside it, which can be unmapped once no
    // command names it.
    using Stamp = std::function<std::optional<std::uint64_t>(const void*, std::size_t)>;
    using Hash = std::uint64_t (*)(const void*, std::size_t);

    explicit MemoryMirror(Hash hash) : hash_(hash) {}

    void use_array(unsigned slot, const void* data, std::size_t size) {
        // Indexed XF loads read the matrix and light arrays, draws the others.
        bind(arrays_[slot % arrays_.size()], data, size, slot < 12 ? Kind::array : Kind::untracked);
    }
    void use_texture(unsigned map, const void* data, std::size_t size) {
        // An EFB copy's destination only names the copy: Dusklight copies to address 1.
        bind(textures_[map % textures_.size()], copy_destination(data) ? nullptr : data, size, Kind::texture);
    }
    const void* bound_texture(unsigned map) const { return textures_[map % textures_.size()].data; }
    void use_palette(const void* data, std::size_t size) { use(data, size, Kind::untracked); }

    void use_copy_destination(const void* data) { copy_destinations_.insert(data); }
    void drop_copy_destination(const void* data) { copy_destinations_.erase(data); }
    bool copy_destination(const void* data) const { return copy_destinations_.count(data) != 0; }

    // draws: false leaves out the arrays only draws read.
    void compare(const Stamp& stamp, bool draws = true);
    void commit();

    struct Range {
        std::size_t size = 0;
        const std::uint8_t* data = nullptr;
        std::uint64_t generation = 0;
        std::uint32_t version = 0;

    private:
        friend class MemoryMirror;
        std::array<std::unique_ptr<std::uint8_t[]>, 2> storage;
        unsigned front = 0;
        std::uint64_t drain = 0;
        std::size_t named = 0;
        struct Check {
            std::size_t size = 0;
            std::optional<std::uint64_t> stamp;
            std::uint64_t used = 0, checked = 0;
            // Hashing reads half as much memory as comparing.
            std::optional<std::uint64_t> hash;
        };
        Check whole, part;
        std::uint64_t used = 0;
        bool unreported = false;
    };
    // The range starts offset bytes before data. Null when the committed drain did not name the memory.
    Range* find(const void* data, std::size_t size, std::size_t& offset);
    bool named(const Range& range, std::size_t size) const { return range.drain == committed_ && size <= range.named; }
    // Zero unless the bytes start a mirrored range.
    std::uint64_t generation(const void* mirrored) const;
    // Ranges from find() stay valid until this advances.
    std::uint64_t layout() const { return layout_; }
    void set_version(Range& range, std::uint32_t version);
    void renew_generations();

    std::uint64_t compared_bytes = 0, copied_bytes = 0;
    starlet::gx::UnreportedWrites unreported;

private:
    enum class Kind : std::uint8_t { texture, array, untracked };
    static constexpr std::uint64_t check_period = 16, idle_drains = 1024;
    struct Use {
        std::size_t size;
        Kind kind;
        bool array_only;
    };
    struct Binding {
        const void* data = nullptr;
        std::size_t size = 0;
        std::uint64_t drain = 0;
        Kind kind = Kind::untracked;
    };
    struct Change {
        const std::uint8_t* source;
        Range* range;
        std::size_t size;
        std::unique_ptr<std::uint8_t[]> storage;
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
    bool same(const Range& range, Range::Check& check, const std::uint8_t* source) const;
    void keep(const Binding& binding, const Stamp& stamp);
    void drop_idle_ranges();

    // Generations start far above HostMemory's own, which take over when the mirror is given up.
    Hash hash_;
    std::uint64_t layout_ = 1, drain_ = 1, committed_ = 0, generations_ = std::uint64_t{1} << 62;
    std::array<Binding, 16> arrays_{};
    std::array<Binding, 8> textures_{};
    std::vector<Binding> replaced_;
    std::unordered_set<const void*> copy_destinations_;
    std::unordered_map<const std::uint8_t*, Use> uses_;
    std::map<const std::uint8_t*, Range> ranges_;
    std::size_t largest_ = 0;
    std::map<const std::uint8_t*, Range> added_;
    std::vector<Change> changes_;
    std::vector<std::pair<Range*, std::size_t>> named_;
    std::unordered_map<const std::uint8_t*, const Range*> by_data_;
};

inline void MemoryMirror::use(const void* data, std::size_t size, Kind kind) {
    if (!data || !size) {
        return;
    }
    const auto [at, added] =
        uses_.try_emplace(static_cast<const std::uint8_t*>(data), Use{size, kind, kind == Kind::array});
    if (!added) {
        at->second.size = std::max(at->second.size, size);
        at->second.kind = std::max(at->second.kind, kind);
        at->second.array_only &= kind == Kind::array;
    }
}

inline void MemoryMirror::bind(Binding& binding, const void* data, std::size_t size, Kind kind) {
    if (binding.data == data && binding.size == size && binding.drain == drain_) {
        return;
    }
    if (binding.data && binding.drain != drain_) {
        replaced_.push_back(binding);
    }
    binding = {data, size, drain_, kind};
    use(data, size, kind);
}

// A draw may read what an earlier drain bound.
inline void MemoryMirror::keep(const Binding& binding, const Stamp& stamp) {
    if (!binding.data || binding.drain == drain_) {
        return;
    }
    if (stamp(binding.data, binding.size)) {
        use(binding.data, binding.size, binding.kind);
    } else if (const auto found = ranges_.find(static_cast<const std::uint8_t*>(binding.data));
               found != ranges_.end()) {
        found->second.used = drain_;
        named_.emplace_back(&found->second, std::min(binding.size, found->second.size));
    }
}

inline void MemoryMirror::compare(const Stamp& stamp, bool draws) {
    for (const auto& binding : replaced_) {
        if (draws || binding.kind != Kind::array) keep(binding, stamp);
    }
    for (const auto& binding : arrays_) {
        if (draws || binding.kind != Kind::array) keep(binding, stamp);
    }
    for (const auto& binding : textures_) keep(binding, stamp);
    replaced_.clear();
    ++drain_;
    for (const auto& [source, use] : uses_) {
        if (draws || !use.array_only) compare(source, use, stamp);
    }
    uses_.clear();
}

inline bool MemoryMirror::same(const Range& range, Range::Check& check, const std::uint8_t* source) const {
    if (check.hash) {
        return hash_(source, check.size) == *check.hash;
    }
    if (std::memcmp(range.data, source, check.size)) {
        return false;
    }
    check.hash = hash_(range.data, check.size);
    return true;
}

inline void MemoryMirror::compare(const std::uint8_t* source, const Use& use, const Stamp& stamp) {
    const auto found = ranges_.find(source);
    // Before the bytes are read, so that the next drain finds a write made meanwhile.
    const auto written = stamp(source, use.size);
    if (found == ranges_.end() || found->second.size < use.size) {
        auto& range = found == ranges_.end() ? added_[source] : found->second;
        const auto spread = (reinterpret_cast<std::uintptr_t>(source) >> 5) % check_period;
        range.whole = {use.size, written, drain_, drain_ - spread, std::nullopt};
        range.part = {};
        range.used = drain_;
        auto storage = allocate(use.size);
        std::memcpy(place(storage.get(), source), source, use.size);
        copied_bytes += use.size;
        changes_.push_back({source, &range, use.size, std::move(storage)});
        return;
    }
    auto& range = found->second;
    range.used = drain_;
    named_.emplace_back(&range, use.size);
    auto& check = use.size == range.size ? range.whole : range.part;
    if (check.size != use.size) {
        check = range.whole;
        check.size = use.size;
        check.hash.reset();
    }
    const bool resumed = drain_ - std::exchange(check.used, drain_) >= check_period;
    const bool reported = !written || !check.stamp || *written > *check.stamp;
    if (use.kind == Kind::texture && !reported && !range.unreported && !resumed &&
        drain_ - check.checked < check_period) {
        return;
    }
    check.stamp = written;
    check.checked = drain_;
    if (&check == &range.whole) {
        range.part = {};
    }
    compared_bytes += use.size;
    if (same(range, check, source)) {
        return;
    }
    range.whole.hash.reset();
    range.part.hash.reset();
    if (use.kind == Kind::texture && !reported && !resumed) {
        range.unreported = true;
        unreported.note(starlet::gx::WriteCheck::texture, reinterpret_cast<std::uintptr_t>(source), use.size);
    }
    auto& back = range.storage[range.front ^ 1];
    if (!back) {
        back = allocate(range.size);
    }
    auto* bytes = place(back.get(), source);
    std::memcpy(bytes, source, use.size);
    std::memcpy(bytes + use.size, range.data + use.size, range.size - use.size);
    copied_bytes += range.size;
    changes_.push_back({source, &range, range.size, nullptr});
}

inline void MemoryMirror::commit() {
    committed_ = drain_;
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
            range->size = change.size;
            largest_ = std::max(largest_, change.size);
            named_.emplace_back(range, change.size);
        } else {
            range->front ^= 1;
        }
        range->data = place(range->storage[range->front].get(), change.source);
        range->generation = ++generations_;
        by_data_[range->data] = range;
    }
    changes_.clear();
    for (const auto& [range, size] : named_) {
        range->named = range->drain == committed_ ? std::max(range->named, size) : size;
        range->drain = committed_;
    }
    named_.clear();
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
        if (named(it->second, offset + size)) {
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
