#pragma once

// Between the guest-side GX SDK (gx_sdk.cpp) and the GPU thread (gpu.cpp).

#include "starlet/os/host_allocation.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace starlet::gx_fifo {

// The functions down to gpu_post are for the guest side.
// gpu_take_buffer may return the buffer once its first `used` bytes have run.
void gpu_submit(std::vector<std::uint8_t>&& bytes, std::size_t used);
// Not cleared.
std::vector<std::uint8_t> gpu_take_buffer(std::size_t size);
// Waits until everything queued so far has run.
void gpu_drain();
bool gpu_idle();
// Run a call on the GPU thread behind what is queued; gpu_call waits for it.
void gpu_call_function(const std::function<void()>& call);
void gpu_post_function(std::function<void()> call);
// In host memory: a guest thread may call while its game heap is gone.
template <class F> void gpu_call(F&& call) {
    os::host_allocation_scope host;
    gpu_call_function(std::function<void()>(std::forward<F>(call)));
}
template <class F> void gpu_post(F&& call) {
    os::host_allocation_scope host;
    gpu_post_function(std::function<void()>(std::forward<F>(call)));
}

// GPU thread: EFB reads after all prior draws.
std::uint32_t gpu_peek_depth(int x, int y);
std::uint32_t gpu_peek_color(int x, int y);

// Raised on the GPU thread in command order. The guest releases the token's snapshot (-1 for none) with
// gpu_release_snapshot.
struct GpuEvents {
    void (*draw_done)() = nullptr;
    void (*token)(std::uint16_t token, int snapshot) = nullptr;
};
void set_gpu_events(GpuEvents events);
// The token register.
std::uint16_t gpu_token();

// The corners, inclusive, of the pixels peeked so far.
struct PeekBounds {
    int x0 = 1, y0 = 1, x1 = 0, y1 = 0;
    bool empty() const { return x0 > x1; }
    void add(int x, int y) {
        if (empty()) *this = {x, y, x, y};
        x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
    }
};
// Guest side: the callback of token read these pixels, so later tokens of that value take a snapshot.
void gpu_note_token_peek(std::uint16_t token, const PeekBounds& read);
void gpu_forget_token_peeks(std::uint16_t token);
// Any thread. False when not read back or outside the region.
bool gpu_peek_snapshot(int index, bool depth, int x, int y, std::uint32_t& value);
// GPU thread, as gpu_release_snapshot. Waits for the readback.
std::uint32_t gpu_peek_snapshot_wait(int index, bool depth, int x, int y);
void gpu_release_snapshot(int index);
// On the GPU thread, except gpu_depth_readback_value (any thread).
int gpu_request_depth_readback();
bool gpu_depth_readback_value(int handle, int x, int y, std::uint32_t& value);
void gpu_wait_depth_readback(int handle);
void gpu_release_depth_readback(int handle);

bool gpu_sync_reads();
// Two frames of up to four groups.
constexpr int peek_group_slots = 8;
// GPU thread. Of the pixels read last time and a margin; without any, of the whole EFB.
void gpu_take_group_snapshot(int slot, std::uint32_t frame, const PeekBounds& read);
void gpu_release_group_snapshot(int slot);
// Any thread. -1 when the slot has no snapshot of that frame.
int gpu_group_snapshot(int slot, std::uint32_t frame);
// GPU thread: see note_efb_poke.
void gpu_note_poke();
// Any thread.
void gpu_count_late_read();

// GPU thread.
void gpu_host_order_array(std::uintptr_t base, std::size_t bytes);
void gpu_big_endian_array(std::uintptr_t base, std::size_t bytes);
void gpu_release_array(std::uintptr_t base);

// Guest side, at each retrace.
void gpu_present(const void* frame_buffer, bool black);

void flush_dirty_state();

// Guest side.
void flush_stage(bool make_room = false);

// Guest side, at VIFlush.
void end_peek_frame_at_flush();

}
