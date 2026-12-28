#pragma once

#include "starlet/gx/decoder.hpp"
#include "starlet/gx/display_copy.hpp"
#include "starlet/gx/efb_peek.hpp"
#include "starlet/gx/texture_copy.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace starlet::gx_fifo {

struct GpuCounters {
    unsigned retraces = 0;
    bool presented = false;             // the last retrace showed a new image
    const void* frame_buffer = nullptr; // the XFB it showed
    bool known_frame_buffer = false;    // a display copy wrote that XFB
    std::uint64_t decoded_bytes = 0;
    unsigned skipped_draws = 0;   // refused by the renderer
    std::uint64_t late_reads = 0; // peek groups and draw-sync callbacks answered one frame late
};

// Called on the GPU thread in command order, unless noted.
class Renderer {
public:
    virtual ~Renderer() = default;
    // Throws to refuse a draw. The GPU thread reports it and skips the draw.
    virtual void draw(const gx::State& state, const gx::Draw& draw, gx::MemoryReader& memory) = 0;
    // Submits the work queued so far.
    virtual void wait_until_idle() = 0;
    // address is the physical address of destination.
    virtual void copy_display(const gx::DisplayCopy& copy, std::uint8_t* destination, std::size_t bytes) = 0;
    virtual void copy_texture(const gx::TextureCopy& copy, std::uint8_t* destination, std::size_t bytes,
                              std::uint32_t address) = 0;
    // Top-left origin, D24 depth, color as 0xAARRGGBB.
    virtual std::uint32_t peek_depth(int x, int y) = 0;
    virtual std::uint32_t peek_color(int x, int y) = 0;
    // Any thread: whether resident texture copies may hold newer bytes of the range. Host transfers then
    // call before_dma_read, which writes them to memory, or before_dma_write, which drops them.
    virtual bool resident_in(const void*, std::size_t) const { return false; }
    virtual void before_dma_read(const void*, std::size_t) {}
    virtual void before_dma_write(const void*, std::size_t) {}
    // For a game whose CPU reads texture copies: copies into the range also reach memory, in issue order.
    virtual void write_back(std::uint32_t, std::size_t, bool) {}
    virtual std::uint64_t write_backs_issued() const { return 0; }
    // Writes the ones read back, up to that count. True once all of them are written.
    virtual bool land_write_backs(std::uint64_t, bool) { return true; }
    // memory takes contents at once, so the renderer need not render the copy.
    virtual void copy_texture_with_contents(const gx::TextureCopy& copy, std::uint8_t* destination, std::size_t bytes,
                                            std::uint32_t address, const std::uint8_t* contents) {
        static_cast<void>(contents);
        copy_texture(copy, destination, bytes, address);
    }
    // See gx::EfbPeekBackend. snapshot_ready and the snapshot peeks run on any thread.
    virtual int snapshot_efb(const gx::EfbRegion&) { return -1; }
    // At full resolution, so peeks match peek_depth and peek_color.
    virtual int snapshot_efb_exact(const gx::EfbRegion& region) { return snapshot_efb(region); }
    virtual bool snapshot_ready(int) const { return true; }
    virtual void wait_snapshot(int) {}
    virtual bool peek_depth_snapshot(int, int, int, std::uint32_t&) const { return false; }
    virtual bool peek_color_snapshot(int, int, int, std::uint32_t&) const { return false; }
    virtual void select_snapshot(int) {}
    virtual void release_snapshot(int) {}
    virtual void retain_snapshot(int) {}
    // Does not wait for the work before it. -1 when the backend only has live reads.
    virtual int request_depth_readback() { return -1; }
    virtual bool depth_readback_value(int, int, int, std::uint32_t&) const { return false; }
    virtual void wait_depth_readback(int) {}
    virtual void release_depth_readback(int) {}
    // Called before decoding starts.
    virtual void set_frame_ahead(bool) {}
    // False when nothing new was shown.
    virtual bool present(const gx::FramebufferView& frame, int drawable_width, int drawable_height, bool black) = 0;
    // RGBA8 rows from the lower left; empty when the renderer cannot read the EFB.
    virtual std::vector<std::uint8_t> readback() = 0;
    // Every 300 retraces with Diagnostics::stats.
    virtual void print_stats(const GpuCounters& gpu) = 0;
};

}
