#pragma once

#include "starlet/gx/state.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace starlet::gx_fifo {

class Renderer;
struct VideoFrame;

// The GPU thread runs the commands that guest threads write. See docs/OS-and-GX-FIFO.md.

struct Diagnostics {
    // Prints counters every 300 retraces.
    bool stats = false;
    // Writes the EFB to <capture_dir>/efb-<retrace>.ppm before the first display copy after each of these
    // retraces. Needs GL on the GPU thread, so no submission thread.
    std::vector<unsigned> efb_dumps;
    std::string capture_dir = "/tmp";
    // From retrace trace_from on.
    int trace_draws = 0;
    unsigned trace_from = 0;
};

struct GpuSetup {
    Renderer* renderer = nullptr;
    gx::EfbLayout efb;
    // Run on the GPU thread, before decoding starts and when it stops.
    std::function<void()> start;
    std::function<void()> stop;
    std::function<void(int&, int&)> drawable_size;
    // Required: if (__GXData->dirtyState) __GXSetDirtyState();
    void (*flush_dirty_state)() = nullptr;
    // Whether GXSetArray arrays hold host-order numbers by default. starlet_gx_big_endian_array and
    // starlet_gx_host_order_array register the exceptions.
    bool arrays_host_order = false;
    // Every EFB peek waits for the GPU instead of reading the previous frame's EFB (docs/OS-and-GX-FIFO.md,
    // EFB peeks). STARLET_GX_SYNC_READS=1 also turns it on.
    bool sync_reads = false;
    // Queues a second frame before the first completes. The GL thread waits less; the picture lags one frame
    // more. STARLET_GX_FRAME_AHEAD=1 also turns it on.
    bool frame_ahead = false;
    // Draw-sync callbacks may read an EFB up to peek_lag_frames older. The GPU thread waits less; what the
    // game derives from it changes later. STARLET_GX_PEEK_LAG=N (1 to 3) sets the frames. sync_reads wins.
    bool peek_lag = false;
    unsigned peek_lag_frames = 1;
    Diagnostics diagnostics;
};

// Needs starlet::os's memory map and arena. Throws std::invalid_argument for an incomplete setup.
void start_gpu(GpuSetup setup);
void stop_gpu();

// The presenter for set_video_presenter. Guest CPU only.
void present(const VideoFrame& frame);

// Guest CPU. See GpuSetup::sync_reads.
std::uint32_t peek_depth(int x, int y);
std::uint32_t peek_color(int x, int y);
// Guest CPU. Call after each GXPokeARGB or GXPokeZ, so that later peeks in this frame see it.
void note_efb_poke();
// Guest CPU. For a game that calls VIFlush more or less than once per picture: call at each picture's end.
// After the first call VIFlush no longer ends the frame for peeks.
void end_picture();
// Guest CPU: the EFB's depth as of every command written so far, without waiting for the GPU. -1 when the
// renderer only has live reads.
int request_depth_readback();
// Waits for the readback.
std::uint32_t readback_depth(int handle, int x, int y);
// False while the readback has not arrived, or for a point outside the EFB.
bool try_readback_depth(int handle, int x, int y, std::uint32_t& value);
// The next request unmaps the values.
void release_depth_readback(int handle);

// Empty when nothing failed. Valid until the next call.
const char* gpu_failure();

}
