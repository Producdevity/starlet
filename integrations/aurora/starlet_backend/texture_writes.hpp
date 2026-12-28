#pragma once

#include <starlet/gx/unreported_writes.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <new>
#include <unordered_set>

namespace aurora::starlet_backend {

struct TextureWriteStats {
    std::uint64_t copies = 0, copied_bytes = 0, overflows = 0, notes = 0, loads = 0, hits = 0;
};

// Decides which texture loads are copied (texture_data): those of pages the game reported writing this frame, or that
// were seen rewritten while in use. A copy serves later loads until a reported write reaches its bytes.
class TextureWrites : public TextureWriteStats {
public:
    static constexpr unsigned page_bits = 12;
    // Copies for one frame, twice, then the kept ones.
    static constexpr std::size_t frame_bytes = 4 << 20, kept_bytes = 12 << 20, frames_bytes = 2 * frame_bytes,
                                 pool_bytes = frames_bytes + kept_bytes;
    // After max_refreshes replaced copies a texture is copied every frame, until quiet_frames pass without a write.
    static constexpr unsigned verify_period = 16, max_refreshes = 4, quiet_frames = 32;

    TextureWrites() : pool_(static_cast<std::uint8_t*>(::operator new(pool_bytes, std::align_val_t(32)))) {}
    const std::uint8_t* pool() const { return pool_; }
    bool in_pool(const void* data) const {
        const auto* p = static_cast<const std::uint8_t*>(data);
        return p >= pool_ && p < pool_ + pool_bytes;
    }
    // On: a frame's copies outlast the next frame's loads.
    void overlap_frames(bool on) { overlap_ = on; }

    void note(const void* pointer, std::size_t size) {
        const auto first = reinterpret_cast<std::uintptr_t>(pointer);
        const auto begin = first >> page_bits;
        const auto end = (first + size - 1) >> page_bits;
        std::lock_guard<std::mutex> lock(mutex_);
        ++notes;
        for (auto page = begin; page <= end && page - begin < 4096; ++page) pages_.insert(page);
        if (kept_.empty()) return;
        auto it = kept_.lower_bound(first > largest_ ? first - largest_ : 0);
        for (; it != kept_.end() && it->first < first + size; ++it)
            if (it->first + it->second.size > first) it->second.rewritten(frames_);
    }

    // data itself, or a copy of it as it is now. copy_destination: data already is a copy Starlet owns.
    const void* load(const void* data, std::size_t size, bool copy_destination) {
        ++loads;
        if (!data || !size || copy_destination) return data;
        const auto at = reinterpret_cast<std::uintptr_t>(data);
        bool written = volatile_.count(data) != 0;
        std::lock_guard<std::mutex> lock(mutex_);
        if (!written)
            for (auto page = at >> page_bits; page <= (at + size - 1) >> page_bits && !written; ++page)
                written = pages_.count(page);
        if (!written) return data;
        volatile_.insert(data);
        auto kept = kept_.find(at);
        if (kept != kept_.end() && kept->second.size == size) {
            auto& k = kept->second;
            const auto* bytes = kept_pool() + k.offset;
            // Finds unreported writes, on a staggered period.
            if (!k.stale && ((frames_ + k.phase) % verify_period != 0 || !std::memcmp(data, bytes, size))) {
                ++hits;
                return bytes;
            }
            if (!k.stale) {
                k.rewritten(frames_);
                unreported.note(starlet::gx::WriteCheck::texture, at, size);
            }
        } else if (kept != kept_.end()) {
            kept->second.replaced(frames_);
        }
        const std::size_t kept_offset = (kept_used_ + 31) & ~std::size_t{31};
        const bool keep =
            kept == kept_.end() || kept->second.refreshes < max_refreshes || kept->second.settled(frames_);
        if (keep && size <= kept_bytes - kept_offset) {
            auto* bytes = pool_ + frames_bytes + kept_offset;
            std::memcpy(bytes, data, size);
            kept_used_ = kept_offset + size;
            largest_ = std::max(largest_, size);
            auto& k = kept_[at];
            if (kept != kept_.end()) ++k.refreshes;
            k.offset = kept_offset;
            k.size = size;
            k.stale = false;
            k.phase = static_cast<std::uint8_t>((at >> 5) % verify_period);
            ++copies;
            copied_bytes += size;
            return bytes;
        }
        if (keep) reset_pending_ = true;
        const std::size_t offset = (used_ + 31) & ~std::size_t{31};
        if (size > frame_bytes - offset) {
            ++overflows;
            return data;
        }
        auto* bytes = pool_ + (overlap_ && frames_ % 2 ? frame_bytes : 0) + offset;
        std::memcpy(bytes, data, size);
        used_ = offset + size;
        ++copies;
        copied_bytes += size;
        return bytes;
    }

    // Main thread, after the frame's FIFO drained. True when the kept copies were dropped to make room; the caller then
    // reports their range as written.
    bool end_frame() {
        used_ = 0;
        std::lock_guard<std::mutex> lock(mutex_);
        ++frames_;
        pages_.clear();
        if (!reset_pending_) return false;
        reset_pending_ = false;
        kept_.clear();
        kept_used_ = 0;
        largest_ = 0;
        return true;
    }
    bool reset_pending() const { return reset_pending_; }
    const std::uint8_t* kept_pool() const { return pool_ + frames_bytes; }

    // By host address.
    starlet::gx::UnreportedWrites unreported;

private:
    struct Kept {
        std::size_t offset = 0, size = 0;
        unsigned refreshes = 0;
        std::uint64_t written = 0; // The frame of the last write, or of a load with another size.
        bool stale = false;
        std::uint8_t phase = 0;
        bool settled(std::uint64_t frame) const { return frame - written >= quiet_frames; }
        void replaced(std::uint64_t frame) {
            if (settled(frame)) refreshes = 0;
            written = frame;
        }
        void rewritten(std::uint64_t frame) {
            replaced(frame);
            stale = true;
        }
    };
    std::uint8_t* pool_;
    std::size_t used_ = 0, kept_used_ = 0, largest_ = 0;
    std::uint64_t frames_ = 0;
    bool reset_pending_ = false, overlap_ = false;
    std::mutex mutex_;
    std::unordered_set<std::uintptr_t> pages_;
    std::unordered_set<const void*> volatile_;
    std::map<std::uintptr_t, Kept> kept_;
};

} // namespace aurora::starlet_backend
