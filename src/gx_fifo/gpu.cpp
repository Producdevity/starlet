#include "gpu_internal.hpp"

#include "starlet/gx/decoder.hpp"
#include "starlet/gx/display_copy.hpp"
#include "starlet/gx/texture_copy.hpp"
#include "starlet/gx_fifo/frame_trace.hpp"
#include "starlet/gx_fifo/gpu.hpp"
#include "starlet/gx/sync_stats.hpp"
#include "starlet/gx_fifo/renderer.hpp"
#include "starlet/os/game_memory.hpp"
#include "starlet/os/guest_cpu.hpp"
#include "starlet/os/host_allocation.hpp"
#include "starlet/os/os_core.hpp"
#include "starlet/os/thread_name.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>

namespace starlet::gx_fifo {
namespace {

using namespace starlet::gx;
using os::host_allocation_scope;

// GPU thread only: registrations are posted to it in FIFO order.
class HostOrderArrays {
public:
    void add(std::uintptr_t begin, std::size_t bytes) { ranges_[begin] = begin + bytes; }
    void remove(std::uintptr_t begin) { ranges_.erase(begin); }
    std::pair<std::uintptr_t, std::uintptr_t> find(std::uintptr_t address) const {
        if (ranges_.empty()) return {0, 0};
        auto it = ranges_.upper_bound(address);
        if (it == ranges_.begin()) return {0, 0};
        --it;
        return address < it->second ? std::make_pair(it->first, it->second)
                                    : std::make_pair(std::uintptr_t{0}, std::uintptr_t{0});
    }
    void to_canonical(std::uintptr_t address, std::uint8_t* bytes, std::size_t size) const {
        if (ranges_.empty()) return;
        auto it = ranges_.upper_bound(address);
        if (it != ranges_.begin()) --it;
        for (; it != ranges_.end() && it->first < address + size; ++it) {
            const std::uintptr_t begin = std::max(it->first, address), end = std::min(it->second, address + size);
            for (std::uintptr_t word = it->first + ((begin - it->first) & ~std::uintptr_t{3}); word + 4 <= end;
                 word += 4) {
                if (word < address) continue;
                std::uint8_t* w = bytes + (word - address);
                std::swap(w[0], w[3]);
                std::swap(w[1], w[2]);
            }
        }
    }

private:
    std::map<std::uintptr_t, std::uintptr_t> ranges_;
};

HostOrderArrays& host_order_arrays() {
    static HostOrderArrays* arrays = [] {
        host_allocation_scope host;
        return new HostOrderArrays;
    }();
    return *arrays;
}

bool arrays_host_order = false;
HostOrderArrays& big_endian_arrays() {
    static HostOrderArrays* arrays = [] {
        host_allocation_scope host;
        return new HostOrderArrays;
    }();
    return *arrays;
}

// Data cache flushes and DMA report every write that the GPU can read.
class PageGenerations {
public:
    static PageGenerations& get() {
        static PageGenerations pages;
        return pages;
    }
    void wrote(const void* data, std::size_t bytes) {
        std::size_t first, end;
        if (!range(data, bytes, first, end)) return;
        const auto generation = counter_.fetch_add(1, std::memory_order_relaxed) + 1;
        for (auto i = first; i < end; ++i) pages_[i].store(generation, std::memory_order_relaxed);
    }
    // 0 outside the arena.
    std::uint64_t generation(const void* data, std::size_t bytes) const {
        std::size_t first, end;
        if (!range(data, bytes, first, end)) return 0;
        std::uint64_t newest = 0;
        for (auto i = first; i < end; ++i) newest = std::max(newest, pages_[i].load(std::memory_order_relaxed));
        return newest;
    }

private:
    static constexpr std::size_t page = 4096;
    PageGenerations() {
        const auto& arena = os::arena();
        count_ = (arena.size + page - 1) / page;
        pages_.reset(new std::atomic<std::uint64_t>[count_]);
        for (std::size_t i = 0; i < count_; ++i) pages_[i].store(1, std::memory_order_relaxed);
    }
    bool range(const void* data, std::size_t bytes, std::size_t& first, std::size_t& end) const {
        const auto& arena = os::arena();
        const auto* p = static_cast<const std::uint8_t*>(data);
        if (!arena.base || !bytes || p < arena.base || p + bytes > arena.base + arena.size) return false;
        first = std::size_t(p - arena.base) / page;
        end = (std::size_t(p - arena.base) + bytes + page - 1) / page;
        return end <= count_;
    }
    std::unique_ptr<std::atomic<std::uint64_t>[]> pages_;
    std::size_t count_ = 0;
    std::atomic<std::uint64_t> counter_{1};
};

void note_cpu_write(const void* data, std::size_t bytes) { PageGenerations::get().wrote(data, bytes); }

class GuestMemory final : public MemoryReader {
public:
    GuestMemory() {
        PageGenerations::get();
        os::set_cpu_write_observer(note_cpu_write);
    }
    bool copy(std::uint32_t address, std::uint8_t* destination, std::size_t size) override {
        const void* source = pointer(address);
        if (!os::game_visible(source, size)) return fail(address, size);
        std::memcpy(destination, source, size);
        host_order_arrays().to_canonical(reinterpret_cast<std::uintptr_t>(source), destination, size);
        return true;
    }
    // Matrix and light arrays hold native floats.
    bool copy_indexed_xf(std::uint8_t, std::uint32_t address, std::uint8_t* destination, std::size_t size) override {
        const void* source = pointer(address);
        if (!os::game_visible(source, size)) return fail(address, size);
        const auto* from = static_cast<const std::uint8_t*>(source);
        std::size_t i = 0;
        for (; i + 4 <= size; i += 4) {
            std::uint32_t word;
            std::memcpy(&word, from + i, 4);
            word = __builtin_bswap32(word);
            std::memcpy(destination + i, &word, 4);
        }
        for (; i < size; ++i) destination[i] = from[i];
        return true;
    }
    ByteView view(std::uint32_t address, std::size_t size) override {
        const void* source = pointer(address);
        if (!os::game_visible(source, size)) return {};
        const auto native = reinterpret_cast<std::uintptr_t>(source);
        const auto range = host_order_arrays().find(native);
        if (range.second && range.first < native + size) return {}; // copy() converts it
        // source_generation gets only the pointer.
        viewed_[source] = size;
        return {static_cast<const std::uint8_t*>(source), size};
    }
    std::uint64_t source_generation(const void* data) override {
        const auto found = viewed_.find(data);
        return found == viewed_.end() ? 0 : generation(data, found->second);
    }
    SourceIdentity source_identity(const void* bytes, std::size_t size) override {
        return {bytes, generation(bytes, size)};
    }
    std::uint64_t range_generation(const MemoryArrayView&, std::uint32_t address, std::size_t size) override {
        return generation(pointer(address), size);
    }
    ByteView begin_borrow(std::uint32_t address, std::size_t size) override {
        const void* source = pointer(address);
        if (!os::game_visible(source, size)) return {};
        const auto native = reinterpret_cast<std::uintptr_t>(source);
        const auto range = host_order_arrays().find(native);
        if (range.second && range.first < native + size) return {};
        return {static_cast<const std::uint8_t*>(source), size};
    }
    void end_borrow() override {}
    MemoryArrayView array_view(std::uint32_t address) override {
        const auto* source = static_cast<const std::uint8_t*>(pointer(address));
        if (!os::game_visible(source, 1)) return {};
        MemoryArrayView v;
        const auto range = host_order_arrays().find(reinterpret_cast<std::uintptr_t>(source));
        if (range.second) {
            v.bytes = {source, std::size_t(range.second - reinterpret_cast<std::uintptr_t>(source))};
            v.host_order = true;
            return v;
        }
        // copy() reads such arrays as stored, so the view must cover every vertex read.
        if (arrays_host_order && !big_endian_arrays().find(reinterpret_cast<std::uintptr_t>(source)).second) {
            v.bytes = {source, region_rest(source)};
            v.host_order = true;
            return v;
        }
        v.bytes = {source, region_rest(source)};
        return v;
    }

private:
    static const void* pointer(std::uint32_t address) { return os::physical_to_native(address); }
    static std::size_t region_rest(const std::uint8_t* source) {
        const auto& arena = os::arena();
        if (source >= arena.base && source < arena.base + arena.size)
            return std::size_t(arena.base + arena.size - source);
        std::uintptr_t begin = 0, end = 0;
        os::image_range(begin, end);
        const auto native = reinterpret_cast<std::uintptr_t>(source);
        if (native >= begin && native < end) return std::size_t(end - native);
        std::size_t visible = 1, step = std::size_t{1} << 30;
        for (; step; step >>= 1)
            if (os::game_visible(source, visible + step)) visible += step;
        return visible;
    }
    // 0 (unknown) for host-order arrays, which native code writes without reporting.
    static std::uint64_t generation(const void* data, std::size_t size) {
        const auto native = reinterpret_cast<std::uintptr_t>(data);
        const auto range = host_order_arrays().find(native);
        if (range.second && range.first < native + size) return 0;
        return PageGenerations::get().generation(data, size);
    }
    bool fail(std::uint32_t address, std::size_t size) {
        if (reported_++ < 8)
            std::fprintf(stderr, "starlet: gx: read of 0x%x bytes at 0x%08x outside game memory\n", unsigned(size),
                         address);
        return false;
    }
    unsigned reported_ = 0;
    std::unordered_map<const void*, std::size_t> viewed_;
};

struct FrameBufferInfo {
    unsigned width = 0, height = 0;
    std::size_t stride = 0;
};

struct Job {
    std::vector<std::uint8_t> bytes;
    std::size_t used = 0;
    std::function<void()> call;
    // Reported writes, in the order of the commands around them.
    std::vector<std::pair<const void*, std::size_t>> writes;
};

// A fresh command buffer costs the guest an allocation and a clear.
class BufferPool {
public:
    std::vector<std::uint8_t> take(std::size_t size) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (auto i = buffers_.rbegin(); i != buffers_.rend(); ++i)
                if (i->size() == size) {
                    std::vector<std::uint8_t> found = std::move(*i);
                    buffers_.erase(std::next(i).base());
                    return found;
                }
        }
        return std::vector<std::uint8_t>(size);
    }
    void give(std::vector<std::uint8_t>&& buffer) {
        if (buffer.empty()) return;
        std::lock_guard<std::mutex> lock(mutex_);
        if (buffers_.size() == 8) buffers_.erase(buffers_.begin());
        buffers_.push_back(std::move(buffer));
    }

private:
    std::mutex mutex_;
    std::vector<std::vector<std::uint8_t>> buffers_;
};
BufferPool buffer_pool;

// One bit per token value whose callback read the EFB, and the pixels it read last time (pack_peek).
std::atomic<std::uint64_t> peek_tokens[1024];
std::atomic<std::uint64_t> peek_bounds[4096];

constexpr std::uint64_t packed_peek_valid = std::uint64_t{1} << 56;
std::uint64_t pack_peek(std::uint16_t token, const PeekBounds& b) {
    return packed_peek_valid | std::uint64_t(b.y1) << 46 | std::uint64_t(b.x1) << 36 | std::uint64_t(b.y0) << 26 |
           std::uint64_t(b.x0) << 16 | token;
}
// Empty when packed is another token's.
PeekBounds unpack_peek(std::uint64_t packed, std::uint16_t token) {
    if (!(packed & packed_peek_valid) || (packed & 0xffff) != token) return {};
    const auto field = [&](unsigned shift) { return int(packed >> shift & 0x3ff); };
    return {field(16), field(26), field(36), field(46)};
}

bool token_reads_efb(std::uint16_t token) {
    return peek_tokens[token >> 6].load(std::memory_order_relaxed) >> (token & 63) & 1;
}

bool sync_reads = false;
// In frames.
unsigned peek_lag = 0;
constexpr unsigned max_peek_lag = 3;
std::atomic<std::uint64_t> late_reads{0};

// The GPU thread publishes index, then frame; held is its own record of the snapshot it must release.
struct GroupSlot {
    std::atomic<int> index{-1};
    std::atomic<std::uint32_t> frame{~0u};
    int held = -1;
};
GroupSlot group_slots[peek_group_slots];

// What a snapshot takes for these reads; an empty region is the whole EFB.
EfbRegion snapshot_region(const PeekBounds& read) {
    constexpr int margin = 32;
    if (read.empty()) return {};
    return {read.x0 - margin, read.y0 - margin, read.x1 - read.x0 + 1 + 2 * margin, read.y1 - read.y0 + 1 + 2 * margin};
}
EfbRegion token_region(std::uint16_t token) {
    return snapshot_region(unpack_peek(peek_bounds[token & 4095].load(std::memory_order_relaxed), token));
}

constexpr std::uint8_t bp_draw_done = 0x45, bp_token = 0x47, bp_token_interrupt = 0x48, bp_copy = 0x52;

class Gpu final : public CommandSink {
public:
    explicit Gpu(GpuSetup setup)
        : setup_(std::move(setup)), renderer_(*setup_.renderer), diagnostics_(setup_.diagnostics),
          trace_draws_(diagnostics_.trace_draws) {
        thread_ = std::thread([this] { run(); });
    }
    ~Gpu() {
        post({{}, 0, [this] { stopping_ = true; }});
        thread_.join();
    }

    void post(Job job) {
        std::lock_guard<std::mutex> lock(mutex_);
        jobs_.push_back(std::move(job));
        ++posted_;
        wake_.notify_one();
    }
    // Drops the copies the queued commands make in the range. False when none are queued.
    bool queue_write(const void* data, std::size_t bytes) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (completed_ >= posted_) return false;
        const std::pair<const void*, std::size_t> range{data, bytes};
        if (!jobs_.empty() && !jobs_.back().writes.empty()) {
            auto& writes = jobs_.back().writes;
            if (writes.back() != range) writes.push_back(range);
            return true;
        }
        Job job;
        job.writes.push_back(range);
        jobs_.push_back(std::move(job));
        ++posted_;
        wake_.notify_one();
        return true;
    }
    // The audio DMA's interrupt cannot wait for the whole drain.
    void drain() {
        std::unique_lock<std::mutex> lock(mutex_);
        const std::uint64_t target = posted_;
        gx::sync_stats::Wait blocked(gx::sync_stats::context("drain-other"));
        const bool take_interrupts = os::on_guest_thread() && !os::in_interrupt();
        while (!done_.wait_for(lock, std::chrono::milliseconds(1), [&] { return completed_ >= target; })) {
            if (!take_interrupts || !os::interrupt_pending()) continue;
            lock.unlock();
            os::checkpoint();
            lock.lock();
        }
    }
    bool idle() {
        std::lock_guard<std::mutex> lock(mutex_);
        return completed_ >= posted_;
    }

    bool draw(const State& state, const Draw& draw, MemoryReader& memory) override {
        try {
            draw_checked(state, draw, memory);
        } catch (const std::exception& error) {
            // Once per message, so that a frequent failure cannot hide the others.
            ++draw_failures_;
            if (reported_failures_.size() < 64 && reported_failures_.insert(error.what()).second) {
                auto f = [&](std::uint16_t a) {
                    float v;
                    const auto w = state.xf(a);
                    std::memcpy(&v, &w, 4);
                    return v;
                };
                std::fprintf(
                    stderr,
                    "starlet: gx: draw skipped at retrace %u: %s (vat %u, %u vertices, cp a0=%08x a1=%08x a2=%08x b0=%08x vcd %08x/%08x, "
                    "xf viewport scale %g %g %g offset %g %g %g)\n",
                    retraces_, error.what(), draw.vat, draw.total_vertices(), state.cp(0xa0), state.cp(0xa1),
                    state.cp(0xa2), state.cp(0xb0), state.cp(0x50), state.cp(0x60), f(0x101a), f(0x101b), f(0x101c),
                    f(0x101d), f(0x101e), f(0x101f));
            }
        }
        return true;
    }

    void draw_checked(const State& state, const Draw& draw, MemoryReader& memory) {
        if (trace_draws_ > 0 && retraces_ >= diagnostics_.trace_from) {
            --trace_draws_;
            trace(state, draw);
        }
        renderer_.draw(state, draw, memory);
    }
    bool observes_bp(std::uint8_t address) const override {
        return address == bp_draw_done || address == bp_token || address == bp_token_interrupt || address == bp_copy;
    }
    bool bp_write(const State& state, std::uint8_t address, std::uint32_t value) override {
        switch (address) {
        case bp_draw_done: {
            gx::sync_stats::Context ctx("draw-done-idle");
            gx::sync_stats::Wait blocked("draw-done-idle (gpu)");
            renderer_.wait_until_idle();
        }
            frame_event('D');
            deliver({true, 0, -1});
            break;
        case bp_token: token_.store(std::uint16_t(value), std::memory_order_release); break;
        case bp_token_interrupt:
            token_.store(std::uint16_t(value), std::memory_order_release);
            {
                gx::sync_stats::Context ctx("draw-sync-idle");
                gx::sync_stats::Wait blocked("draw-sync-idle (gpu)");
                renderer_.wait_until_idle();
            }
            deliver(token_interrupt(std::uint16_t(value)));
            break;
        case bp_copy: copy(state, value); break;
        default: break;
        }
        return true;
    }
    bool invalidate_vertices() override { return true; }

    std::uint32_t peek_depth(int x, int y) { return renderer_.peek_depth(x, y); }
    std::uint32_t peek_color(int x, int y) { return renderer_.peek_color(x, y); }
    std::uint16_t token() const { return token_.load(std::memory_order_acquire); }
    void set_events(GpuEvents events) { events_ = events; }
    bool peek_snapshot(int index, bool depth, int x, int y, std::uint32_t& value) const {
        return depth ? renderer_.peek_depth_snapshot(index, x, y, value)
                     : renderer_.peek_color_snapshot(index, x, y, value);
    }
    std::uint32_t peek_snapshot_wait(int index, bool depth, int x, int y) {
        renderer_.wait_snapshot(index);
        std::uint32_t value = 0;
        if (peek_snapshot(index, depth, x, y, value)) return value;
        renderer_.select_snapshot(index);
        value = depth ? renderer_.peek_depth(x, y) : renderer_.peek_color(x, y);
        renderer_.select_snapshot(-1);
        return value;
    }
    void release_snapshot(int index) { renderer_.release_snapshot(index); }
    int request_depth_readback() { return renderer_.request_depth_readback(); }
    bool depth_readback_value(int handle, int x, int y, std::uint32_t& value) const {
        return renderer_.depth_readback_value(handle, x, y, value);
    }
    void wait_depth_readback(int handle) { renderer_.wait_depth_readback(handle); }
    void release_depth_readback(int handle) { renderer_.release_depth_readback(handle); }
    void take_group_snapshot(int slot, std::uint32_t frame, const EfbRegion& region) {
        auto& s = group_slots[slot];
        s.frame.store(~0u, std::memory_order_relaxed);
        if (s.held >= 0) renderer_.release_snapshot(s.held);
        s.held = renderer_.snapshot_efb_exact(region);
        s.index.store(s.held, std::memory_order_relaxed);
        s.frame.store(frame, std::memory_order_release);
    }
    void release_group_snapshot(int slot) {
        auto& s = group_slots[slot];
        s.frame.store(~0u, std::memory_order_relaxed);
        if (s.held >= 0) renderer_.release_snapshot(s.held);
        s.held = -1;
        s.index.store(-1, std::memory_order_relaxed);
    }
    void note_poke() { poked_ = true; }

    void present(const void* frame_buffer, bool black) {
        frame_event('P', std::uint32_t(reinterpret_cast<std::uintptr_t>(frame_buffer)));
        int width = 0, height = 0;
        if (setup_.drawable_size) setup_.drawable_size(width, height);
        FramebufferView view;
        const auto found = frame_buffers_.find(reinterpret_cast<std::uintptr_t>(frame_buffer));
        if (!black && found != frame_buffers_.end()) {
            const auto& info = found->second;
            view.bytes = {static_cast<const std::uint8_t*>(frame_buffer), info.stride * info.height};
            view.width = info.width;
            view.height = info.height;
            view.stride = info.stride;
        }
        const auto& dumps = diagnostics_.efb_dumps;
        if (std::find(dumps.begin(), dumps.end(), retraces_ + 1) != dumps.end()) dump_pending_ = retraces_ + 1;
        const bool presented = renderer_.present(view, width, height, view.bytes.data == nullptr);
        ++retraces_;
        if (diagnostics_.stats && retraces_ % 300 == 0) {
            GpuCounters counters;
            counters.retraces = retraces_;
            counters.presented = presented;
            counters.frame_buffer = frame_buffer;
            counters.known_frame_buffer = found != frame_buffers_.end();
            counters.decoded_bytes = decoded_;
            counters.skipped_draws = draw_failures_;
            counters.late_reads = late_reads.load(std::memory_order_relaxed);
            renderer_.print_stats(counters);
            print_decoder_counts();
        }
    }

    std::string failure() {
        std::lock_guard<std::mutex> lock(mutex_);
        return failure_;
    }

    bool on_thread() const { return std::this_thread::get_id() == thread_.get_id(); }
    bool resident_in(const void* data, std::size_t bytes) const { return renderer_.resident_in(data, bytes); }
    void before_dma(const void* data, std::size_t bytes, bool write) {
        try {
            if (write) renderer_.before_dma_write(data, bytes);
            else renderer_.before_dma_read(data, bytes);
        } catch (const std::exception& error) {
            report(std::string("GX results around a DMA failed: ") + error.what());
        }
    }

private:
    static std::uint32_t word(std::uint8_t address, std::uint32_t value) {
        return std::uint32_t{address} << 24 | (value & 0xffffff);
    }

    void trace(const State& state, const Draw& draw) {
        auto f = [&](std::uint16_t a) {
            float v;
            const auto w = state.xf(a);
            std::memcpy(&v, &w, 4);
            return v;
        };
        std::printf(
            "gx draw: prim 0x%02x vat %u verts %u viewport %g %g %g %g %g %g proj %g %g %g %g %g %g type %u "
            "pos0 %g %g %g %g gen 0x%06x vtx %02x%02x%02x%02x mtxidx %u row %g %g %g %g | %g %g %g %g | %g %g %g %g "
            "normal %u pnidx %u bprev %llu xfrev %llu xfmem %llu retrace %u bpstate %llu tevreg %06x %06x\n",
            draw.primitive, draw.vat, draw.total_vertices(), f(0x101a), f(0x101b), f(0x101c), f(0x101d), f(0x101e),
            f(0x101f), f(0x1020), f(0x1021), f(0x1022), f(0x1023), f(0x1024), f(0x1025), state.xf(0x1026), f(0), f(1),
            f(2), f(3), state.bp(0), draw.vertices.data[0], draw.vertices.data[1], draw.vertices.data[2],
            draw.vertices.data[3], state.matrix_index(0), f(state.matrix_index(0) * 4u + 0),
            f(state.matrix_index(0) * 4u + 1), f(state.matrix_index(0) * 4u + 2), f(state.matrix_index(0) * 4u + 3),
            f(state.matrix_index(0) * 4u + 4), f(state.matrix_index(0) * 4u + 5), f(state.matrix_index(0) * 4u + 6),
            f(state.matrix_index(0) * 4u + 7), f(state.matrix_index(0) * 4u + 8), f(state.matrix_index(0) * 4u + 9),
            f(state.matrix_index(0) * 4u + 10), f(state.matrix_index(0) * 4u + 11), unsigned(draw.layout.normal.mode),
            unsigned(draw.layout.matrix_indices[0]), (unsigned long long)state.bp_state_revision(),
            (unsigned long long)state.xf_register_revision(), (unsigned long long)state.xf_memory_revision(), retraces_,
            (unsigned long long)state.bp_state_revision(), state.bp(0xe2), state.bp(0xe3));
        std::printf("gx bp changes:");
        for (unsigned a = 0; a < 256; ++a)
            if (state.bp(std::uint8_t(a)) != traced_bp_[a]) {
                std::printf(" %02x=%06x", a, state.bp(std::uint8_t(a)));
                traced_bp_[a] = state.bp(std::uint8_t(a));
            }
        std::printf("\n");
    }

    void print_decoder_counts() {
        const auto& c = decoder_->counts();
        unsigned long long draws = 0, indexed = 0;
        for (unsigned op = 0x80; op <= 0xb8; op += 8) draws += c.general[op];
        for (unsigned op : {0x20u, 0x28u, 0x30u, 0x38u}) indexed += c.general[op];
        std::printf(
            "gpu decode: fast bp %llu cp %llu xf %llu nop %llu; general bp %llu cp %llu xf %llu indexed xf %llu "
            "draws %llu calls %llu; lists %llu (%llu bytes)\n",
            (unsigned long long)c.fast_bp, (unsigned long long)c.fast_cp, (unsigned long long)c.fast_xf,
            (unsigned long long)c.nops, (unsigned long long)c.general[0x61], (unsigned long long)c.general[0x08],
            (unsigned long long)c.general[0x10], indexed, draws, (unsigned long long)c.general[0x40],
            (unsigned long long)c.lists, (unsigned long long)c.list_bytes);
    }

    void dump_efb(unsigned retrace) {
        const auto pixels = renderer_.readback();
        const std::string path = diagnostics_.capture_dir + "/efb-" + std::to_string(retrace) + ".ppm";
        if (pixels.empty()) {
            std::fprintf(stderr, "starlet: gx: the renderer read back no EFB for %s\n", path.c_str());
            return;
        }
        const int w = EfbLayout::width, h = int(pixels.size() / 4 / EfbLayout::width);
        if (FILE* f = std::fopen(path.c_str(), "wb")) {
            std::fprintf(f, "P6\n%d %d\n255\n", w, h);
            for (int y = h - 1; y >= 0; --y)
                for (int x = 0; x < w; ++x) std::fwrite(&pixels[(std::size_t(y) * w + x) * 4], 1, 3, f);
            std::fclose(f);
            std::printf("gpu: EFB written to %s\n", path.c_str());
        } else {
            std::fprintf(stderr, "starlet: gx: cannot write %s\n", path.c_str());
        }
    }

    void copy(const State& state, std::uint32_t value) {
        const std::uint32_t address = ((state.bp(0x4b) & 0xffffff) << 5) & (os::gx_window_size - 1);
        auto* destination = static_cast<std::uint8_t*>(os::physical_to_native(address));
        const bool clear = (value >> 11) & 1;
        if ((value >> 14) & 1) {
            if (dump_pending_) {
                dump_efb(dump_pending_);
                dump_pending_ = 0;
            }
            const auto plan =
                plan_display_copy(state,
                                  {word(0x49, state.bp(0x49)), word(0x4a, state.bp(0x4a)), word(0x4d, state.bp(0x4d)),
                                   // Without the execute bits (clear, to-XFB).
                                   value & 0xffffu & ~((1u << 11) | (1u << 14))},
                                  clear);
            const std::size_t bytes = display_copy_bytes(plan);
            if (!os::game_visible(destination, bytes)) {
                std::fprintf(stderr, "starlet: gx: display copy to 0x%08x outside game memory\n", address);
                return;
            }
            renderer_.copy_display(plan, destination, bytes);
            PageGenerations::get().wrote(destination, bytes);
            next_display_frame();
            frame_buffers_[reinterpret_cast<std::uintptr_t>(destination)] = {unsigned(plan.width),
                                                                             unsigned(plan.height), plan.stride};
        } else {
            const bool depth = (state.bp(0x43) & 7) == 3;
            const auto plan = plan_texture_copy(state,
                                                {word(0x49, state.bp(0x49)), word(0x4a, state.bp(0x4a)),
                                                 word(0x4d, state.bp(0x4d)), word(0x52, value), depth},
                                                clear);
            const std::size_t bytes = texture_copy_bytes(plan);
            if (!os::game_visible(destination, bytes)) {
                std::fprintf(stderr, "starlet: gx: texture copy to 0x%08x outside game memory\n", address);
                return;
            }
            renderer_.copy_texture(plan, destination, bytes, address);
            PageGenerations::get().wrote(destination, bytes);
        }
    }

    void new_decoder() {
        Limits limits;
        limits.merge_primitives = true;
        decoder_ = std::make_unique<Decoder>(memory_, *this, limits, setup_.efb);
    }

    void run() {
        os::name_thread("gx-gpu");
        os::set_guest_allocation(false);
        if (setup_.start) setup_.start();
        gx::sync_stats::state(std::string("frame_ahead_requested=") + (setup_.frame_ahead ? "1" : "0"));
        if (setup_.frame_ahead) renderer_.set_frame_ahead(true);
        new_decoder();
        while (!stopping_) {
            Job job;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                // Only later GL work collects a token's snapshot. With none queued, wait here: the guest may be waiting
                // for that token.
                while (!pending_.empty() && jobs_.empty()) {
                    if (wake_.wait_for(lock, std::chrono::milliseconds(1), [&] { return !jobs_.empty(); })) break;
                    lock.unlock();
                    if (!settle(pending_.front())) {
                        gx::sync_stats::Context ctx("token-snapshot-wait");
                        gx::sync_stats::Wait blocked("token-snapshot-wait (gpu)");
                        renderer_.wait_snapshot(awaited_snapshot());
                    }
                    pump();
                    lock.lock();
                }
                {
                    gx::sync_stats::Wait idle("gpu-idle-no-jobs");
                    wake_.wait(lock, [&] { return !jobs_.empty(); });
                }
                job = std::move(jobs_.front());
                jobs_.pop_front();
            }
            try {
                if (job.used) feed({job.bytes.data(), job.used});
            } catch (const std::exception& error) {
                const auto& st = decoder_->state();
                char detail[160];
                std::snprintf(detail, sizeof detail, " (bp 00=%06x 22=%06x 43=%06x 44=%06x 68=%06x)", st.bp(0x00),
                              st.bp(0x22), st.bp(0x43), st.bp(0x44), st.bp(0x68));
                report(std::string("GX command failed: ") + error.what() + detail);
                decoder_->recover();
                try {
                    run_dropped_draw_done({job.bytes.data(), job.used});
                } catch (const std::exception& again) {
                    report(std::string("GX command failed: ") + again.what());
                    decoder_->recover();
                }
            }
            buffer_pool.give(std::move(job.bytes));
            // A failed call leaves the command stream as it was, so the decoder needs no recovery.
            try {
                if (job.call) job.call();
            } catch (const std::exception& error) {
                report(std::string("GX call failed: ") + error.what());
            }
            for (const auto& w : job.writes)
                if (resident_in(w.first, w.second)) before_dma(w.first, w.second, true);
            pump();
            std::lock_guard<std::mutex> lock(mutex_);
            ++completed_;
            done_.notify_all();
        }
        if (setup_.stop) setup_.stop();
    }

    // What GXSetDrawDone writes last, before GXFlush's padding NOPs.
    static constexpr std::uint8_t draw_done_write[5] = {0x61, 0x45, 0x00, 0x00, 0x02};

    void feed(gx::ByteView bytes) {
        decoded_ += bytes.size;
        for (;;) {
            const auto status = decoder_->feed(bytes);
            if (status) return;
            report("GX command stream failed: " + status.message);
            decoder_->recover();
            if (status.resume && status.resume < bytes.size) {
                bytes = {bytes.data + status.resume, bytes.size - status.resume};
                continue;
            }
            run_dropped_draw_done(bytes);
            return;
        }
    }
    // A game waiting for the draw done at the end of a dropped submission still gets it.
    void run_dropped_draw_done(gx::ByteView bytes) {
        std::size_t end = bytes.size;
        while (end && !bytes.data[end - 1]) --end;
        if (end <= sizeof draw_done_write ||
            std::memcmp(bytes.data + end - sizeof draw_done_write, draw_done_write, sizeof draw_done_write) != 0)
            return;
        if (!decoder_->feed({draw_done_write, sizeof draw_done_write})) decoder_->recover();
    }

    void report(const std::string& message) {
        std::fprintf(stderr, "starlet: %s\n", message.c_str());
        std::lock_guard<std::mutex> lock(mutex_);
        if (failure_.empty()) failure_ = message;
    }

    unsigned dump_pending_ = 0;
    GpuSetup setup_;
    Renderer& renderer_;
    const Diagnostics& diagnostics_;
    GuestMemory memory_;
    std::unique_ptr<Decoder> decoder_;
    std::unordered_map<std::uintptr_t, FrameBufferInfo> frame_buffers_;
    GpuEvents events_;
    // Holds back itself and every later interrupt until the snapshot or a fallback is read back.
    struct Interrupt {
        bool draw_done;
        std::uint16_t token;
        int snapshot;
        std::array<int, max_peek_lag> fallbacks{{-1, -1, -1}};
    };
    std::deque<Interrupt> pending_;
    // By token value and its order among that value's tokens in the frame.
    struct TokenGroup {
        std::uint16_t token;
        unsigned ordinal, frame;
        int snapshot;
        // Newest first.
        std::array<int, max_peek_lag> past{{-1, -1, -1}};
        std::array<unsigned, max_peek_lag> past_frames{};
        void drop_past(Renderer& renderer) {
            for (int& p : past)
                if (p >= 0) renderer.release_snapshot(p), p = -1;
        }
    };
    std::vector<TokenGroup> token_groups_;
    std::vector<std::pair<std::uint16_t, unsigned>> token_counts_;
    unsigned display_frame_ = 0;
    bool poked_ = false;
    // Draw-sync EFB reads: docs/OS-and-GX-FIFO.md, EFB peeks.
    Interrupt token_interrupt(std::uint16_t token) {
        if (!events_.token || !token_reads_efb(token)) return {false, token, -1};
        const EfbRegion region = token_region(token);
        if (sync_reads) return {false, token, renderer_.snapshot_efb(region)};
        unsigned ordinal = 0;
        auto count =
            std::find_if(token_counts_.begin(), token_counts_.end(), [&](const auto& c) { return c.first == token; });
        if (count == token_counts_.end()) token_counts_.push_back({token, 1});
        else ordinal = count->second++;
        auto group = std::find_if(token_groups_.begin(), token_groups_.end(),
                                  [&](const TokenGroup& g) { return g.token == token && g.ordinal == ordinal; });
        if (group == token_groups_.end())
            group = token_groups_.insert(token_groups_.end(), TokenGroup{token, ordinal, ~0u, -1});
        const int current = renderer_.snapshot_efb(region);
        Interrupt i{false, token, -1};
        if (peek_lag && group->snapshot >= 0 && group->frame + 1 == display_frame_ && !poked_) {
            i.snapshot = group->snapshot;
            renderer_.retain_snapshot(group->snapshot);
            for (unsigned k = 0; k < peek_lag && group->past[k] >= 0 && group->past_frames[k] + 2 + k == display_frame_;
                 ++k) {
                i.fallbacks[k] = group->past[k];
                renderer_.retain_snapshot(group->past[k]);
            }
            if (group->past[peek_lag - 1] >= 0) renderer_.release_snapshot(group->past[peek_lag - 1]);
            for (unsigned k = peek_lag - 1; k > 0; --k) {
                group->past[k] = group->past[k - 1];
                group->past_frames[k] = group->past_frames[k - 1];
            }
            group->past[0] = group->snapshot;
            group->past_frames[0] = group->frame;
            if (i.fallbacks[0] < 0) gx::sync_stats::note("token: answered from last frame's snapshot", 0);
            late_reads.fetch_add(1, std::memory_order_relaxed);
        } else if (group->snapshot >= 0 && group->frame + 1 == display_frame_ && !poked_) {
            i.snapshot = group->snapshot;
            late_reads.fetch_add(1, std::memory_order_relaxed);
            gx::sync_stats::note("token: answered from last frame's snapshot", 0);
        } else {
            group->drop_past(renderer_);
            gx::sync_stats::note(group->snapshot < 0 ? "token: first appearance of its group, own snapshot"
                                 : group->frame + 1 != display_frame_ ? "token: group skipped a frame, own snapshot"
                                                                      : "token: EFB poked this frame, own snapshot",
                                 0);
            if (group->snapshot >= 0) renderer_.release_snapshot(group->snapshot);
            if (current >= 0) i.snapshot = renderer_.snapshot_efb(region);
        }
        group->frame = display_frame_;
        group->snapshot = current;
        return i;
    }
    void next_display_frame() {
        ++display_frame_;
        token_counts_.clear();
        poked_ = false;
        for (auto it = token_groups_.begin(); it != token_groups_.end();) {
            if (it->frame + 1 >= display_frame_) {
                ++it;
                continue;
            }
            if (it->snapshot >= 0) renderer_.release_snapshot(it->snapshot);
            it->drop_past(renderer_);
            it = token_groups_.erase(it);
        }
    }
    void raise(const Interrupt& i) {
        if (i.draw_done) {
            if (events_.draw_done) events_.draw_done();
        } else if (events_.token) {
            events_.token(i.token, i.snapshot);
        } else if (i.snapshot >= 0) {
            renderer_.release_snapshot(i.snapshot);
        }
    }
    void deliver(const Interrupt& i) {
        if (pending_.empty() && i.snapshot < 0) return raise(i);
        pending_.push_back(i);
        pump();
    }
    // Uses the newest snapshot that is read back and releases the others. False when there is none yet.
    bool settle(Interrupt& i) {
        static const char* const answered[max_peek_lag + 1] = {"token: answered from last frame's snapshot",
                                                               "token: answered from the snapshot two frames back",
                                                               "token: answered from the snapshot three frames back",
                                                               "token: answered from the snapshot four frames back"};
        if (i.snapshot >= 0 && !renderer_.snapshot_ready(i.snapshot)) {
            unsigned k = 0;
            while (k < max_peek_lag && i.fallbacks[k] >= 0 && !renderer_.snapshot_ready(i.fallbacks[k])) ++k;
            if (k == max_peek_lag || i.fallbacks[k] < 0) return false;
            renderer_.release_snapshot(i.snapshot);
            i.snapshot = i.fallbacks[k];
            i.fallbacks[k] = -1;
            gx::sync_stats::note(answered[k + 1], 0);
        } else if (i.fallbacks[0] >= 0) {
            gx::sync_stats::note(answered[0], 0);
        }
        for (int& f : i.fallbacks)
            if (f >= 0) renderer_.release_snapshot(f), f = -1;
        return true;
    }
    void pump() {
        // No interrupt waits for written-back copies.
        renderer_.land_write_backs(renderer_.write_backs_issued(), false);
        while (!pending_.empty() && settle(pending_.front())) {
            const Interrupt i = pending_.front();
            pending_.pop_front();
            raise(i);
        }
    }
    int awaited_snapshot() const {
        const Interrupt& i = pending_.front();
        for (unsigned k = max_peek_lag; k > 0; --k)
            if (i.fallbacks[k - 1] >= 0) return i.fallbacks[k - 1];
        return i.snapshot;
    }
    std::atomic<std::uint16_t> token_{0};
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable wake_, done_;
    std::deque<Job> jobs_;
    std::uint64_t posted_ = 0, completed_ = 0;
    bool stopping_ = false;
    std::string failure_;
    unsigned retraces_ = 0;
    unsigned draw_failures_ = 0;
    std::set<std::string> reported_failures_;
    int trace_draws_;
    std::uint32_t traced_bp_[256] = {};
    std::uint64_t decoded_ = 0;
};

std::unique_ptr<Gpu> gpu;

void (*dirty_state)() = nullptr;
std::string last_failure;

// Any thread. The GPU and GL threads never wait for a guest or DMA thread, so the wait ends.
void note_dma(const void* data, std::size_t bytes, bool write) {
    Gpu* g = gpu.get();
    if (!g || !bytes) return;
    if (g->on_thread()) return g->before_dma(data, bytes, write);
    if (!g->resident_in(data, bytes)) {
        if (!write) return;
        host_allocation_scope host;
        // With nothing queued, a copy decoded since the first check is resident now.
        if (g->queue_write(data, bytes) || !g->resident_in(data, bytes)) return;
    }
    gx::sync_stats::Context ctx(write ? "dma-write-wait" : "dma-read-wait");
    gpu_call([g, data, bytes, write] { g->before_dma(data, bytes, write); });
}

}

void start_gpu(GpuSetup setup) {
    if (!setup.renderer) throw std::invalid_argument("GpuSetup needs a renderer");
    if (!setup.flush_dirty_state) throw std::invalid_argument("GpuSetup needs flush_dirty_state");
    if (!setup.efb.valid()) throw std::invalid_argument("GpuSetup has an invalid EFB layout");
    arrays_host_order = setup.arrays_host_order;
    if (gpu) throw std::logic_error("the GPU thread is already running");
    const char* exact = std::getenv("STARLET_GX_SYNC_READS");
    sync_reads = setup.sync_reads || (exact && std::strcmp(exact, "1") == 0);
    const char* lag = std::getenv("STARLET_GX_PEEK_LAG");
    const unsigned lag_frames = lag && lag[0] >= '1' && lag[0] <= '3' && !lag[1] ? unsigned(lag[0] - '0') : 0;
    peek_lag = sync_reads
                   ? 0
                   : std::max(lag_frames, setup.peek_lag ? std::clamp(setup.peek_lag_frames, 1u, max_peek_lag) : 0u);
    const char* ahead = std::getenv("STARLET_GX_FRAME_AHEAD");
    setup.frame_ahead = setup.frame_ahead || (ahead && std::strcmp(ahead, "1") == 0);
    host_allocation_scope host;
    dirty_state = setup.flush_dirty_state;
    gpu = std::make_unique<Gpu>(std::move(setup));
    os::set_dma_observer(note_dma);
}

void stop_gpu() {
    host_allocation_scope host;
    os::set_dma_observer(nullptr);
    gpu.reset();
}

void flush_dirty_state() {
    if (!dirty_state) {
        std::fprintf(stderr, "starlet: gx: GXFlush before start_gpu\n");
        std::abort();
    }
    dirty_state();
}

void gpu_submit(std::vector<std::uint8_t>&& bytes, std::size_t used) {
    host_allocation_scope host;
    gpu->post({std::move(bytes), used, {}});
}

std::vector<std::uint8_t> gpu_take_buffer(std::size_t size) {
    host_allocation_scope host;
    return buffer_pool.take(size);
}

void gpu_drain() {
    host_allocation_scope host;
    gpu->drain();
}

bool gpu_idle() {
    host_allocation_scope host;
    return gpu->idle();
}

void gpu_post_function(std::function<void()> call) {
    host_allocation_scope host;
    gpu->post({{}, 0, std::move(call)});
}

void gpu_call_function(const std::function<void()>& call) {
    host_allocation_scope host;
    gpu->post({{}, 0, call});
    gpu->drain();
}

std::uint32_t gpu_peek_depth(int x, int y) { return gpu->peek_depth(x, y); }
std::uint32_t gpu_peek_color(int x, int y) { return gpu->peek_color(x, y); }

void set_gpu_events(GpuEvents events) {
    gpu_call([events] { gpu->set_events(events); });
}

std::uint16_t gpu_token() { return gpu->token(); }

void gpu_note_token_peek(std::uint16_t token, const PeekBounds& read) {
    peek_tokens[token >> 6].fetch_or(std::uint64_t{1} << (token & 63), std::memory_order_relaxed);
    peek_bounds[token & 4095].store(pack_peek(token, read), std::memory_order_relaxed);
}

void gpu_forget_token_peeks(std::uint16_t token) {
    peek_tokens[token >> 6].fetch_and(~(std::uint64_t{1} << (token & 63)), std::memory_order_relaxed);
}

bool gpu_peek_snapshot(int index, bool depth, int x, int y, std::uint32_t& value) {
    return gpu->peek_snapshot(index, depth, x, y, value);
}

std::uint32_t gpu_peek_snapshot_wait(int index, bool depth, int x, int y) {
    return gpu->peek_snapshot_wait(index, depth, x, y);
}

void gpu_release_snapshot(int index) { gpu->release_snapshot(index); }

int gpu_request_depth_readback() { return gpu->request_depth_readback(); }
bool gpu_depth_readback_value(int handle, int x, int y, std::uint32_t& value) {
    return gpu->depth_readback_value(handle, x, y, value);
}
void gpu_wait_depth_readback(int handle) { gpu->wait_depth_readback(handle); }
void gpu_release_depth_readback(int handle) { gpu->release_depth_readback(handle); }

bool gpu_sync_reads() { return sync_reads; }

void gpu_take_group_snapshot(int slot, std::uint32_t frame, const PeekBounds& read) {
    gpu->take_group_snapshot(slot, frame, snapshot_region(read));
}
void gpu_release_group_snapshot(int slot) { gpu->release_group_snapshot(slot); }
int gpu_group_snapshot(int slot, std::uint32_t frame) {
    const auto& s = group_slots[slot];
    if (s.frame.load(std::memory_order_acquire) != frame) return -1;
    return s.index.load(std::memory_order_relaxed);
}
void gpu_note_poke() { gpu->note_poke(); }
void gpu_count_late_read() { late_reads.fetch_add(1, std::memory_order_relaxed); }

void gpu_present(const void* frame_buffer, bool black) {
    gpu_post([frame_buffer, black] { gpu->present(frame_buffer, black); });
}

void gpu_host_order_array(std::uintptr_t base, std::size_t bytes) { host_order_arrays().add(base, bytes); }
void gpu_big_endian_array(std::uintptr_t base, std::size_t bytes) { big_endian_arrays().add(base, bytes); }
void gpu_release_array(std::uintptr_t base) {
    host_order_arrays().remove(base);
    big_endian_arrays().remove(base);
}

const char* gpu_failure() {
    host_allocation_scope host;
    last_failure = gpu ? gpu->failure() : std::string();
    return last_failure.c_str();
}

}
