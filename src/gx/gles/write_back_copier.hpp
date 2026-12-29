#pragma once

#include "gl_util.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace starlet::gx::gl {

struct WriteBack {
    std::uint64_t sequence = 0;
    std::uint32_t token = 0;
    std::size_t bytes = 0; // the copy's span from token
    // In RGBA8 pixels. packed: the GPU wrote the copy's own encoded bytes, four to a pixel.
    int width = 0, height = 0;
    bool packed = false;
    GLuint texture = 0, framebuffer = 0; // the copy's resident target
    int row = 0;                         // its first row in its readback
    // Copied out on the copier's thread.
    bool copier = false;
    std::vector<std::uint8_t> texels;
};

// Write-backs read back together, rows stacked: a readback costs the GL thread about 1 ms at any size on the Flip's
// Mali.
struct Readback {
    std::vector<std::shared_ptr<WriteBack>> write_backs;
    int width = 0, height = 0;
    bool copier = false;
    GLuint pack = 0; // GL thread, as are fence and flushed
    GLsync fence = nullptr;
    // A flush can end a render pass early on a tiler, so polls flush once.
    bool flushed = false;
    // The GL thread unmaps it after the copier releases pack.
    const std::uint8_t* mapped = nullptr;
    std::uint64_t last() const { return write_backs.back()->sequence; }
};

using PixelPack = std::pair<GLuint, GLsizeiptr>; // Name and bytes.

// Copies mapped readbacks out on a thread of its own, because the Flip's Mali reads mappings at about 85 MB/s.
class WriteBackCopier {
public:
    ~WriteBackCopier() { stop(); }
    void start();
    void stop();
    void push(std::shared_ptr<Readback> r);
    // Without the thread.
    void copy_out(Readback& r);
    // The last sequence copied out.
    std::uint64_t copied() const { return copied_.load(std::memory_order_acquire); }
    void wait(std::uint64_t sequence);
    // Buffers of copied readbacks, still mapped.
    std::vector<PixelPack> take_released();
    std::uint64_t copy_us() const { return copy_us_.load(std::memory_order_relaxed); }
    // GL thread, once stopped.
    void destroy();

private:
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable wake_, done_;
    std::deque<std::shared_ptr<Readback>> queue_;
    std::vector<PixelPack> released_;
    std::atomic<std::uint64_t> copied_{0}, copy_us_{0};
    bool stopping_ = false;
};
}
