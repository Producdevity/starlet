#pragma once

#include "efb_reader.hpp"
#include "efb_shape.hpp"
#include "efb_surfaces.hpp"
#include "gl_util.hpp"
#include "gpu_traits.hpp"
#include "starlet/gx/gles/renderer.hpp"
#include "texel_store.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace starlet::gx::gl {

// Copies of the EFB's colour and depth that peeks read without waiting for the GPU.
class EfbSnapshots {
public:
    using Pixels = std::vector<std::uint8_t>;
    struct Request {
        std::size_t index;
        std::uint64_t generation;
        int scale, row0, row_count, column0, column_count;
    };
    struct Taken {
        int index; // -1 when all slots are in use.
        std::optional<Request> request;
    };
    EfbSnapshots(const EfbShape& efb, EfbSurfaces& surfaces, const GpuTraits& gpu, RenderPass& pass, EfbReader& reader,
                 TexelStore& texels)
        : efb_(efb), surfaces_(surfaces), gpu_(gpu), pass_(pass), reader_(reader), texels_(texels) {}

    // Owner thread. Snapshots with no EFB write between them share a slot; a new one needs its request rendered.
    // scale: 1, 2 or 4. strip_depth: the rows below the frame, or null.
    Taken take(const EfbRegion& requested, int scale, std::uint64_t writes, std::shared_ptr<const Pixels> strip_depth);
    bool known(int index) const { return index >= 0 && std::size_t(index) < busy_.size(); }
    bool taken(int index) const { return known(index) && busy_[std::size_t(index)]; }
    void retain(int index) { ++refs_[std::size_t(index)]; }
    void release(int index);
    void release_all();
    // -1 when peeks read the live EFB.
    void select(int index) { selected_ = index; }
    int selected() const { return selected_; }

    // Any thread that holds the snapshot.
    bool ready(int index) const;
    // Null unless ready and inside the snapshot's region.
    const std::uint8_t* pixel(int index, int x, int y, bool color) const;
    const Pixels* strip_depth(int index) const { return strip_depth_[std::size_t(index)].get(); }

    // GL thread.
    void render(const Request& request);
    bool pending() const { return !pending_.empty(); }
    // wait forces that slot's readback. flush: submit queued commands first, for an idle GL thread.
    void collect(int wait = -1, bool flush = false);
    // From the texture, which also holds what the region left out.
    void read_pixel(std::size_t index, int x, int y, bool color, std::uint8_t* pixel);
    void read_depth(std::size_t index, int x, int y, int width, int height, std::uint8_t* pixels);
    void destroy();

private:
    // scale: the divisor its textures and pack buffer were made for.
    struct Snapshot {
        std::array<GLuint, 2> textures{}; // Depth, colour.
        GLuint framebuffer = 0, pack = 0;
        GLsync ready = nullptr;
        bool busy = false;
        int scale = 0;
    };
    struct PendingRead {
        std::size_t index;
        std::uint64_t generation;
    };
    static constexpr std::size_t slots = 16;
    void store(const Snapshot& snapshot, int row0, int row_count, int column0, int column_count);
    GLsizeiptr pack_bytes(int scale) const { return GLsizeiptr(2 * (efb_.width / scale)) * (efb_.height / scale) * 4; }
    // Rows hold the packed depth, then the colour, of one scaled EFB row.
    std::size_t offset(int x, int y, bool color, int scale) const {
        const int width = efb_.width / scale;
        return (std::size_t((efb_.height - 1 - y) / scale) * 2 * width + (color ? width : 0) + x / scale) * 4;
    }

    const EfbShape& efb_;
    EfbSurfaces& surfaces_;
    const GpuTraits& gpu_;
    RenderPass& pass_;
    EfbReader& reader_;
    TexelStore& texels_;
    // Owner thread.
    std::vector<bool> busy_;
    std::vector<unsigned> refs_;
    int last_ = -1, selected_ = -1;
    std::uint64_t last_writes_ = 0;
    // The GL thread maps a slot's readback once its fence signals, then publishes the generation. The mapping lasts
    // until the slot's next snapshot.
    std::array<std::atomic<std::uint64_t>, slots> generation_{}, readable_{};
    std::array<const std::uint8_t*, slots> pixels_{};
    // Set before the slot's generation is published. Empty means the whole EFB.
    std::array<EfbRegion, slots> region_{};
    std::array<std::size_t, slots> mapped_from_{}, mapped_bytes_{};
    std::array<int, slots> scale_{};
    std::array<std::shared_ptr<const Pixels>, slots> strip_depth_{};
    // GL thread.
    std::vector<Snapshot> snapshots_;
    std::vector<PendingRead> pending_;
};
}
