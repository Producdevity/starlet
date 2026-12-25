#pragma once

#include "starlet/gx/state.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace starlet::gx_fifo {

class Renderer;
struct VideoFrame;

// The GPU thread, which decodes and renders the commands guest threads write through
// starlet/compat/gx_fifo.h. See docs/OS-and-GX-FIFO.md.

struct Diagnostics {
    // Renderer and decoder counters every 300 retraces.
    bool stats = false;
    // Writes the EFB to <capture_dir>/efb-<retrace>.ppm just before the first display copy after each of
    // these retraces. The renderer's GL work must run on the GPU thread (no submission thread).
    std::vector<unsigned> efb_dumps;
    std::string capture_dir = "/tmp";
    // Prints the state of this many draws from retrace trace_from on.
    int trace_draws = 0;
    unsigned trace_from = 0;
};

struct GpuSetup {
    Renderer* renderer = nullptr;
    // The game's EFB frame.
    gx::EfbLayout efb;
    // Run on the GPU thread before decoding starts (adopt the renderer, start its submission thread) and
    // when it stops.
    std::function<void()> start;
    std::function<void()> stop;
    // Called on the GPU thread.
    std::function<void(int&, int&)> drawable_size;
    // Required. GXFlush calls it first to do what the SDK's does with the game's own __GXData:
    // if (__GXData->dirtyState) __GXSetDirtyState();
    void (*flush_dirty_state)() = nullptr;
    // On, GXSetArray arrays hold host-order numbers at their own width, except ranges registered with
    // starlet_gx_big_endian_array. Off, they hold big-endian GX bytes, except ranges registered with
    // starlet_gx_host_order_array.
    bool arrays_host_order = false;
    // On, every EFB peek reads the EFB as of its point in the command stream and waits for the GPU. Off,
    // peeks are answered from one frame earlier where possible (docs/OS-and-GX-FIFO.md, EFB peeks).
    // STARLET_GX_SYNC_READS=1 turns it on as well.
    bool sync_reads = false;
    // The renderer may queue a second frame for the GPU before the first completes: the GL thread waits
    // less, and the picture lags the input by one frame more. STARLET_GX_FRAME_AHEAD=1 turns it on as well.
    bool frame_ahead = false;
    // A draw-sync callback whose snapshot is not read back yet gets one up to peek_lag_frames older, so the
    // GPU thread waits less. What the game derives from it (a sun flare's occlusion) changes that much
    // later, and the game may run that many frames further ahead of the GPU. STARLET_GX_PEEK_LAG=N (1 to 3)
    // turns it on with N frames. sync_reads overrides it.
    bool peek_lag = false;
    unsigned peek_lag_frames = 1;
    Diagnostics diagnostics;
};

// starlet::os's memory map and arena must be set; the GX SDK and VI calls need the GPU thread running.
// Throws std::invalid_argument for an incomplete setup.
void start_gpu(GpuSetup setup);
void stop_gpu();

// The presenter for set_video_presenter: queues the frame behind the commands written so far. Guest CPU only.
void present(const VideoFrame& frame);

// Guest CPU: GXPeekZ and GXPeekARGB, answered as GpuSetup::sync_reads describes.
std::uint32_t peek_depth(int x, int y);
std::uint32_t peek_color(int x, int y);
// Guest CPU: a port that provides GXPokeARGB or GXPokeZ calls this after each write, so that peeks until
// the next frame see it.
void note_efb_poke();
// Guest CPU: the EFB's depth as of every command written so far, without waiting for the GPU to execute
// them. Returns a handle for release_depth_readback, or -1 when the renderer only has live reads.
int request_depth_readback();
// What peek_depth would have returned at the request; waits for the readback.
std::uint32_t readback_depth(int handle, int x, int y);
// Does not wait: false while the readback has not arrived, or for a point outside the EFB.
bool try_readback_depth(int handle, int x, int y, std::uint32_t& value);
// Read nothing through the handle afterwards: the values are the GPU's own buffer, which the next request unmaps.
void release_depth_readback(int handle);

// The first GX command stream failure, or an empty string. Valid until the next call.
const char* gpu_failure();

}
