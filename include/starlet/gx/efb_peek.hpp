#pragma once

#include <cstdint>

namespace starlet::gx {
// Native EFB pixels, top-left origin. Empty means the whole EFB.
struct EfbRegion {
    int x = 0, y = 0, width = 0, height = 0;
    bool empty() const { return width <= 0 || height <= 0; }
    bool contains(int px, int py) const { return empty() || (px >= x && px < x + width && py >= y && py < y + height); }
};
class EfbPeekBackend {
public:
    virtual ~EfbPeekBackend() = default;
    // Waits for prior draws. Native EFB coordinates, top-left origin. Depth is D24, color 0xAARRGGBB.
    virtual std::uint32_t peek_depth(int x, int y) = 0;
    virtual std::uint32_t peek_color(int x, int y) = 0;
    // Optional: keeps the EFB as of all prior draws for draw-sync callbacks that run later. Returns -1 to keep
    // callbacks synchronous.
    virtual int snapshot_efb() { return -1; }
    // Reads back only region in advance; a peek outside it waits for the GPU.
    virtual int snapshot_efb(const EfbRegion&) { return snapshot_efb(); }
    // Any thread: whether peeks at the snapshot answer without waiting.
    virtual bool snapshot_ready(int) const { return true; }
    // Recording thread.
    virtual void wait_snapshot(int) {}
    // Any thread, while the snapshot is held. False when it is not ready or the pixel is outside the region.
    virtual bool peek_depth_snapshot(int, int, int, std::uint32_t&) const { return false; }
    virtual bool peek_color_snapshot(int, int, int, std::uint32_t&) const { return false; }
    // Later peeks read this snapshot; -1 is the live EFB.
    virtual void select_snapshot(int) {}
    virtual void release_snapshot(int) {}
    // Adds a reference; release it with release_snapshot.
    virtual void retain_snapshot(int) {}
    virtual void release_snapshots() {}
};
} // namespace starlet::gx
