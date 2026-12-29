#pragma once

#include "gpu_traits.hpp"
#include "pass_context.hpp"
#include "starlet/gx/gles/direct.hpp"
#include "starlet/gx/texture_copy.hpp"
#include "texel_store.hpp"
#include "write_back_copier.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace starlet::gx::gl {

// Returns the texels of copies the game's CPU also reads to memory, in issue order.
class WriteBacks {
public:
    // start: queues read_back on the GL thread.
    WriteBacks(PassContext& passes, const GpuTraits& gpu, TexelStore& texels,
               std::function<void(std::shared_ptr<Readback>)> start)
        : passes_(passes), gpu_(gpu), texels_(texels), start_(std::move(start)) {}

    // Owner thread.
    void watch(std::uint32_t token, std::size_t bytes, bool on);
    bool watches(std::uint32_t token, std::size_t bytes) const;
    std::uint64_t issued() const { return sequence_; }
    // The sequence of the newest one in the range that has not landed, or 0.
    std::uint64_t newest_in(std::uint32_t token, std::size_t bytes) const;
    std::shared_ptr<WriteBack> create(const TextureCopy& p, std::uint32_t token, std::size_t bytes, bool threaded);
    void issue(const std::shared_ptr<WriteBack>& w, const GlesDirect::ResidentTarget& target);
    // Packed copies share a readback until 2 ms pass without another: Bianco Hills copies five goop maps in a row.
    void start_idle_batch();
    void start_batch();
    void start_through(std::uint64_t sequence);
    // Null if none up to through waits to land.
    WriteBack* oldest(std::uint64_t through) const;
    void landed() { issued_.pop_front(); }
    bool read(std::uint64_t sequence) const { return read_.load(std::memory_order_acquire) >= sequence; }
    bool arrived(const WriteBack& w) const { return w.copier ? copier_.copied() >= w.sequence : read(w.sequence); }
    void wait_copied(std::uint64_t sequence) { copier_.wait(sequence); }

    // GL thread.
    // Leaves next_framebuffer bound.
    void read_back(const std::shared_ptr<Readback>& r, GLuint next_framebuffer);
    bool pending() const { return !fenced_.empty(); }
    // Forces readbacks up to sequence through. flush: submit queued commands first, for an idle GL thread.
    void collect(std::uint64_t through = 0, bool flush = false);

    std::uint64_t issue_us() const { return issue_us_.load(std::memory_order_relaxed); }
    std::uint64_t copy_us() const { return copier_.copy_us(); }
    void stop() { copier_.stop(); }
    // GL thread, once stopped.
    void destroy();

private:
    struct PackTarget {
        int width = 0, height = 0;
        GLuint texture = 0, framebuffer = 0;
    };
    void start(std::vector<std::shared_ptr<WriteBack>> write_backs);
    void reuse_released_packs();
    const PackTarget& pack_target(int width, int height);
    void begin_packing(const PackTarget& target);
    void pack_tiles(const WriteBack& w);

    PassContext& passes_;
    const GpuTraits& gpu_;
    TexelStore& texels_;
    const std::function<void(std::shared_ptr<Readback>)> start_;
    WriteBackCopier copier_;
    std::vector<std::pair<std::uint32_t, std::size_t>> ranges_;
    std::deque<std::shared_ptr<WriteBack>> issued_; // Not yet landed.
    std::vector<std::shared_ptr<WriteBack>> batch_; // Packed ones not yet read back.
    std::chrono::steady_clock::time_point last_batched_;
    std::uint64_t sequence_ = 0;
    std::atomic<std::uint64_t> read_{0}, issue_us_{0};
    // GL thread.
    std::deque<std::shared_ptr<Readback>> fenced_;
    std::vector<PixelPack> spare_packs_;
    std::vector<PackTarget> pack_targets_;
    GLuint program_ = 0;
    GLint origin_ = -1;
};
}
