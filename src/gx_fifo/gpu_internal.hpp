#pragma once

// Between the guest-side GX SDK (gx_sdk.cpp) and the GPU thread (gpu.cpp).

#include "starlet/os/host_allocation.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace starlet::gx_fifo {

// Guest side: queues the first `used` bytes. Once they have run, gpu_take_buffer may return the buffer.
void gpu_submit(std::vector<std::uint8_t>&& bytes, std::size_t used);
// Guest side: a buffer of `size` bytes, not cleared.
std::vector<std::uint8_t> gpu_take_buffer(std::size_t size);
// Guest side: waits until the GPU thread has run everything queued so far.
void gpu_drain();
// Guest side: whether it has. Does not wait.
bool gpu_idle();
// Guest side: runs call on the GPU thread behind what is queued so far; gpu_call waits for it, gpu_post
// does not.
void gpu_call_function(const std::function<void()>& call);
void gpu_post_function(std::function<void()> call);
// The std::function is made in host memory, since a guest thread may call while its game heap is gone.
template<class F> void gpu_call(F&& call) {
    os::host_allocation_scope host;
    gpu_call_function(std::function<void()>(std::forward<F>(call)));
}
template<class F> void gpu_post(F&& call) {
    os::host_allocation_scope host;
    gpu_post_function(std::function<void()>(std::forward<F>(call)));
}

// GPU thread: EFB reads after all prior draws.
std::uint32_t gpu_peek_depth(int x, int y);
std::uint32_t gpu_peek_color(int x, int y);

// The pixel engine's interrupts, raised on the GPU thread in command order. A token whose callback read
// the EFB before carries an EFB snapshot, which the guest releases with gpu_release_snapshot; others
// carry -1.
struct GpuEvents {
    void (*draw_done)() = nullptr;
    void (*token)(std::uint16_t token, int snapshot) = nullptr;
};
void set_gpu_events(GpuEvents events);
// The token register.
std::uint16_t gpu_token();

// Guest side: the draw-sync callback of token read EFB pixels within (x0, y0)-(x1, y1), so later tokens
// of that value snapshot the EFB.
void gpu_note_token_peek(std::uint16_t token, int x0, int y0, int x1, int y1);
// Any thread: a snapshot's pixel once read back and inside its read-back region, else false.
bool gpu_peek_snapshot(int index, bool depth, int x, int y, std::uint32_t& value);
// GPU thread: a snapshot's pixel, waiting for its readback (and queued GL work outside its region).
std::uint32_t gpu_peek_snapshot_wait(int index, bool depth, int x, int y);
// GPU thread: the snapshot may be reused.
void gpu_release_snapshot(int index);
// Renderer::request_depth_readback and its companions, on the GPU thread; gpu_depth_readback_value on any.
int gpu_request_depth_readback();
bool gpu_depth_readback_value(int handle, int x, int y, std::uint32_t& value);
void gpu_wait_depth_readback(int handle);
void gpu_release_depth_readback(int handle);

// GpuSetup::sync_reads, or STARLET_GX_SYNC_READS=1.
bool gpu_sync_reads();
// Slots for the guest's peek groups: two frames of up to four.
constexpr int peek_group_slots = 8;
// Pixels around those last read that a snapshot takes too.
constexpr int peek_margin = 32;
// GPU thread: replaces the slot's snapshot with an exact one of the region as of now, for that guest
// frame. An empty region is the whole EFB.
void gpu_take_group_snapshot(int slot, std::uint32_t frame, int x, int y, int width, int height);
void gpu_release_group_snapshot(int slot);
// Any thread: the slot's snapshot if it was taken for frame, else -1.
int gpu_group_snapshot(int slot, std::uint32_t frame);
// GPU thread: the CPU wrote EFB pixels (note_efb_poke).
void gpu_note_poke();
// Any thread: for the stats line.
void gpu_count_late_read();

// GPU thread: byte order registrations (starlet/compat/gx_fifo.h).
void gpu_host_order_array(std::uintptr_t base, std::size_t bytes);
void gpu_big_endian_array(std::uintptr_t base, std::size_t bytes);
void gpu_release_array(std::uintptr_t base);

// Guest side, at each retrace.
void gpu_present(const void* frame_buffer, bool black);

// Guest side: GpuSetup::flush_dirty_state.
void flush_dirty_state();

// Guest side: hands the staged bytes of a linked FIFO to the GPU thread.
void flush_stage(bool make_room = false);

// Guest side, at VIFlush: a frame of peek groups ends.
void end_peek_frame();

}
