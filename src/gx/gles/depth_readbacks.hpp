#pragma once

#include "efb_reader.hpp"
#include "efb_shape.hpp"
#include "efb_surfaces.hpp"
#include "gl_util.hpp"

#include <array>
#include <atomic>
#include <cstdint>

namespace starlet::gx::gl {

// The EFB's depth as of a request, read by any thread once ready.
class DepthReadbacks {
public:
    struct Taken {
        int handle;               // -1 when all slots are in use.
        std::uint64_t generation; // 0 when an earlier request serves it, else for render.
    };
    DepthReadbacks(const EfbShape& efb, EfbSurfaces& surfaces, RenderPass& pass, EfbReader& reader)
        : efb_(efb), surfaces_(surfaces), pass_(pass), reader_(reader) {}

    // Owner thread. Requests with no EFB write between them share a slot.
    Taken take(std::uint64_t writes);
    bool taken(int handle) const {
        return handle >= 0 && std::size_t(handle) < slots_.size() && slots_[std::size_t(handle)].refs;
    }
    void release(int handle) { --slots_[std::size_t(handle)].refs; }

    // Any thread that holds the handle.
    bool ready(int handle) const { return slots_[std::size_t(handle)].ready(); }
    // Null unless ready and inside the frame.
    const std::uint8_t* pixel(int handle, int x, int y) const;

    // GL thread.
    void render(const Taken& taken);
    bool pending() const;
    void collect();
    // Waits for the GPU.
    void finish(int handle);
    void destroy();

private:
    struct Slot {
        GLuint pack = 0;
        GLsync fence = nullptr;
        // Mapped until the slot's next request, because callers read a few pixels of it.
        const std::uint8_t* pixels = nullptr;
        // The owner bumps requested; the GL thread sets published once that request's pixels are mapped.
        std::atomic<std::uint64_t> requested{0}, published{0};
        std::uint64_t fenced = 0; // GL thread: the current fence's request
        unsigned refs = 0;
        std::uint64_t writes = 0;
        bool ready() const {
            return published.load(std::memory_order_acquire) == requested.load(std::memory_order_acquire);
        }
    };
    void map(Slot& d);
    const EfbShape& efb_;
    EfbSurfaces& surfaces_;
    RenderPass& pass_;
    EfbReader& reader_;
    std::array<Slot, 4> slots_;
};
}
