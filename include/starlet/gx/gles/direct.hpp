#pragma once

#include "starlet/gx/gles/program_builder.hpp"
#include "starlet/gx/gles/program_cache.hpp"
#include "starlet/gx/direct.hpp"
#include "starlet/gx/texture_copy.hpp"
#include "starlet/gx/unreported_writes.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace starlet::gx {
namespace gl {
class RenderPass;
}

struct GlesDirectLimits {
    // Decoded textures kept for later frames. Those of this frame and the previous one stay up to texture_bytes_in_use:
    // evicting them would decode and upload them again every frame.
    std::size_t texture_bytes = 32 * 1024 * 1024, texture_bytes_in_use = 96 * 1024 * 1024;
    std::size_t textures = 1024;
    std::size_t programs = 256;
    std::size_t segment_bytes = 16 * 1024 * 1024;
    // Converted indexed geometry, reused while its FIFO bytes and array spans compare equal.
    std::size_t geometry_bytes = 32 * 1024 * 1024;
    std::size_t geometries = 8192;
    // Smaller indexed draws stream. Resident draws can be instanced.
    unsigned geometry_min_vertices = 8;
    // On every use instead of once per frame.
    bool verify_textures = false;
    DirectShading shading = DirectShading::exact;
    // EFB pixels per draw-sync snapshot sample along each axis (1, 2 or 4). 0: quarter resolution with fast shading,
    // full resolution otherwise.
    int snapshot_scale = 0;
    GuardBand guard_band = GuardBand::reject;
    FractionalViewport fractional_viewport = FractionalViewport::reject;
    // Directory for linked program binaries; empty disables it. With fast shading, the words of every linked program
    // are added to programs.list there.
    std::string program_cache;
    std::vector<std::string> program_lists;
    // With fast shading and a cache, missing programs are built in the background and their draws skipped meanwhile.
    // Otherwise the GL thread compiles them before the draw.
    bool background_programs = true;
    // The GL thread links a program itself once its draws have waited unready_link_ms and no builder worker has started
    // it; 0 always waits for the builder. It does so at most every unready_link_interval_ms, because a scene that
    // needs many programs would stall for all their links (seconds on Mali).
    unsigned unready_link_ms = 67, unready_link_interval_ms = 500;
    GlesProgramBuilderPolicy builder_policy;
    // For destination memory whose writes nobody reports, such as a recompiled game's RAM: resident copies stamp up to
    // 64 32-byte blocks of their destination (first and last included) and are used only while every stamp is
    // intact. A game that reuses the memory breaks a stamp, and its bytes then stay.
    bool stamp_resident_copies = false;
    bool vertex_fog = false;
    // Recorders that create many geometry buffers in one burst can reserve more unbound GL buffer names.
    // The other object pools and all buffer storage budgets are unchanged.
    bool larger_buffer_name_pool = false;
    // Optional: refill unbound buffer names before presentation and wait only for the pending refill.
    bool schedule_buffer_name_refill = false;
};
// An EFB texture copy held only on the GPU: memory at destination is stale until the copy is materialized. texture
// holds the texels that the copy's sample format decodes.
struct GlesResidentCopy {
    std::uint32_t token = 0;
    std::size_t bytes = 0;
    unsigned texture = 0;
    unsigned framebuffer = 0; // Attached once, as reattachment revalidates on Mali.
    TextureCopy plan;
    std::uint8_t* destination = nullptr;
    std::size_t capacity = 0;
    // Nonzero when the destination is stamped; see GlesDirectLimits::stamp_resident_copies.
    std::uint64_t stamp = 0;
    // write_back is the sequence number of a written-back copy (GlesRenderer::write_back), which is not stamped.
    // expected: the bytes its memory holds while the game leaves it alone, first the old ones, then the copy's own
    // once they landed.
    std::uint64_t write_back = 0;
    std::shared_ptr<const std::vector<std::uint8_t>> expected;
    bool landed = false;
    // The frame its memory last compared equal to expected.
    mutable std::uint64_t verified = ~std::uint64_t{0};
    // Sorted, disjoint byte ranges [first, second) from destination that newer copies replaced.
    std::vector<std::pair<std::size_t, std::size_t>> covered;
    // None means that the copy writes all its bytes.
    TextureCopyRows rows;
    std::uint64_t serial = 0;
    // A host transfer, not a newer copy, wrote some of the covered bytes.
    bool written = false;
    mutable bool overwritten = false;
    void write_stamps() const;
    bool stamped(std::size_t block) const;
    // Whether every stamp, or for a written-back copy every expected byte, outside the covered ranges still holds.
    bool intact() const;
    // Offsets from destination, as below.
    bool covers(std::size_t begin, std::size_t end) const;
    // True once the covered ranges span all bytes the copy writes.
    bool cover(std::size_t begin, std::size_t end);
    // Whether the copy writes a byte of the range that is not covered.
    bool owns(std::size_t begin, std::size_t end) const;
    // Calls f(begin, end) in order for each range the copy writes and no newer copy covers, until f returns false;
    // returns false then.
    template <class F> bool each_owned(F f) const;
    // Encodes the texture's RGBA8 texels into memory, except the covered ranges.
    void store(const std::vector<std::uint8_t>& pixels) const;
};
template <class F> bool GlesResidentCopy::each_owned(F f) const {
    const bool contiguous = !rows.count || rows.bytes >= rows.stride;
    const std::size_t count = contiguous ? 1 : rows.count;
    for (std::size_t row = 0; row < count; ++row) {
        std::size_t from = contiguous ? 0 : row * rows.stride;
        const std::size_t to = contiguous ? bytes : std::min(bytes, from + rows.bytes);
        for (const auto& r : covered) {
            if (r.second <= from) continue;
            if (r.first >= to) break;
            if (from < r.first && !f(from, r.first)) return false;
            from = std::max(from, r.second);
        }
        if (from < to && !f(from, to)) return false;
    }
    return true;
}
struct GlesDirectStats {
    std::uint64_t draws = 0, zero_area = 0, submissions = 0, segments = 0, vertex_bytes = 0;
    std::uint64_t resident_copies = 0, resident_hits = 0, materialized = 0;
    std::uint64_t dma_overwritten = 0;
    // before_read and before_write calls that reached a resident byte.
    std::uint64_t dma_settled = 0;
    // GPU copies of a resident copy's top-left part for smaller lookups (also in resident_hits).
    std::uint64_t resident_crops = 0;
    // CI4/CI8 lookups over a resident I4/I8 copy, with the palette applied on the GPU (also in resident_hits).
    std::uint64_t resident_palettes = 0;
    // Lookups over memory that copies partly replace: composed on the GPU (also in resident_hits), or not possible, so
    // that the copies were materialized.
    std::uint64_t resident_composed = 0, resident_fallbacks = 0;
    std::uint64_t geometry_hits = 0, geometry_misses = 0, geometry_validated_bytes = 0;
    std::uint64_t static_stream_bytes = 0;
    std::uint64_t stream_reuses = 0, stream_updates = 0, stream_verified = 0;
    std::size_t geometry_bytes = 0, geometries = 0;
    std::uint64_t dropped_draws = 0;
    std::uint64_t program_misses = 0, state_plans = 0, batched_draws = 0, culled_draws = 0, culled_clusters = 0;
    std::uint64_t state_hits = 0, state_misses = 0, program_hits = 0;
    std::uint64_t state_reuses = 0, raster_plan_hits = 0, texture_plan_hits = 0;
    std::uint64_t raster_snapshots = 0, state_snapshot_bytes = 0;
    // GXMatrices blocks; GXTransform and GXPost blocks; bytes of uniform data handed to the GL thread.
    std::uint64_t uniform_blocks = 0, shared_blocks = 0, uniform_bytes = 0;
    std::uint64_t texture_uploads = 0, texture_validations = 0, texture_hash_bytes = 0, texture_mutations = 0;
    // Mutated textures updated in place, and the texels of their changed rows.
    std::uint64_t texture_row_updates = 0, texture_row_texels = 0;
    std::size_t texture_bytes = 0, textures = 0, programs = 0;
    std::uint64_t program_link_us = 0;
    // While the program builder compiled their program.
    std::uint64_t unready_draws = 0;
    // Programs whose draws were skipped, by their wait since the request: within 33, 67, 133 and 267 ms, and longer;
    // the longest wait. Then those the GL thread linked itself after unready_link_ms, and its longest such link.
    std::array<std::uint64_t, 5> program_waits{};
    std::uint64_t program_wait_max_ms = 0, fallback_links = 0, fallback_link_max_ms = 0;
    // Refused by the driver; their draws are skipped.
    std::uint64_t rejected_programs = 0;
    // Added to the previous resident draw.
    std::uint64_t instanced_draws = 0;
    std::uint64_t zero_alpha_draws = 0;
    std::uint64_t vertex_fog_draws = 0;
    std::uint64_t strip_tiles = 0;
    std::uint64_t texture_lookups = 0;
    GlesProgramCacheStats program_cache;
};

// Whether the GL thread links a program the builder has not delivered: once its draws have waited link_ms since the
// request (0: never), and no sooner than interval_ms after its last such link ended (since_link).
bool link_unready_program(bool requested, std::chrono::milliseconds waited, unsigned link_ms,
                          std::chrono::milliseconds since_link = std::chrono::milliseconds::max(),
                          unsigned interval_ms = 0);

// Owner-thread direct draw path. Each draw is fully read from State and source memory before returning, without GL
// calls. flush() hands the recorded segment to Target::execute; call it before any other EFB access. Texture
// sources are hashed once per frame (or on every use when verifying) and after writes reported to invalidate().
class GlesDirect {
public:
    // A segment that draws only inside one strip rectangle and whose first draw covers it, so the strip's old pixels
    // are not read. depth: that draw also writes the depth.
    struct StripTile {
        RasterRect rectangle;
        bool depth = false;
    };
    struct TilePlace {
        unsigned framebuffer = 0;
        int column = 0;
    };
    struct Target {
        unsigned framebuffer = 0; // GLuint of the EFB.
        // The EFB color texture alone, for segments without depth, so tilers neither load nor store the depth buffer.
        unsigned color_framebuffer = 0;
        gl::RenderPass* pass = nullptr;
        // Converts the EFB to the pixel format; true if GL state changed.
        std::function<bool(bool rgba6)> format;
        // Writes a resident copy's bytes to memory, outside its covered ranges, after all earlier GL work.
        std::function<void(const GlesResidentCopy&)> materialize;
        // Runs GL work on the context's thread after earlier work, waiting for it when asked. Unset: inline.
        std::function<void(std::function<void()>, bool wait)> execute;
        unsigned strip_framebuffer = 0;
        int divisor = 1;
        // On the GL thread, down to settle_copy.
        // Before draws into the strip: runs the strip's waiting clears with it bound, so they start its pass. True if
        // it ran any; the strip is then bound and the scissor, colour and depth masks changed.
        std::function<bool()> strip_clears;
        // Before a segment's draws: runs what waits for the EFB, and for the strip when the segment draws there. Work
        // through execute leaves it waiting.
        std::function<void(bool strip)> before_draws;
        // The target for strip tiles, and this one's column.
        std::function<TilePlace(const StripTile&)> strip_tile;
        // Before a resident copy's texture is used: renders the copy if it still waits.
        std::function<void(unsigned texture)> settle_copy;
        // Any thread: none for unknown words.
        std::function<std::optional<GlesInternalPrograms::Sources>(const std::vector<std::uint32_t>& words)>
            internal_sources;
    };
    GlesDirect(GlesDirectLimits, FramebufferFetch, Target);
    ~GlesDirect();
    GlesDirect(const GlesDirect&) = delete;
    GlesDirect& operator=(const GlesDirect&) = delete;
    void draw(const State&, const Draw&, MemoryReader&, TextureCmprModel);
    // GL thread: links one of the renderer's own programs through the cache in program_cache/internal and
    // adds words to programs.list.
    unsigned link_internal(const std::vector<std::uint32_t>& words, const std::string& vertex,
                           const std::string& fragment);
    // GL context thread, before a potentially blocking presentation.
    void prepare_present_names();
    void flush();
    // As flush(), but the recorded draws are not rendered. Their textures, programs and geometry still reach the GL
    // side.
    void discard_draws();
    std::uint64_t rendered_flushes() const;
    // Grows when a segment first uses a state that draws into the strip.
    std::uint64_t strip_states() const;
    void next_frame();
    void invalidate(const void* data, std::size_t size);
    // Registers a GPU-resident copy at token and returns its texture and a framebuffer to render into. Overlapped
    // copies are replaced; partly overlapped ones keep their other bytes on the GPU. Call after flush(), and flush()
    // again before rendering into the target, whose creation is queued.
    struct ResidentTarget {
        unsigned texture = 0, framebuffer = 0;
    };
    // write_back: the sequence number of a copy that also reaches memory (GlesRenderer::write_back), or 0. landed:
    // memory already holds the copy's bytes (GlesRenderer::copy_texture_known). Neither kind is stamped.
    ResidentTarget resident_copy(const TextureCopy&, std::uint32_t token, std::uint8_t* destination,
                                 std::size_t capacity, std::uint64_t write_back = 0, bool landed = false);
    // Whether token's resident copy is like this one, and it and its memory both hold contents.
    bool holds_copy(const TextureCopy&, std::uint32_t token, const std::uint8_t* destination,
                    const std::uint8_t* contents) const;
    // Stores a written-back copy's texels (encoded: its own bytes) outside its covered ranges. False, with nothing
    // written, when the copy is gone or the game changed its memory first.
    bool land_write_back(std::uint32_t token, std::uint64_t write_back, std::vector<std::uint8_t> texels, bool encoded);
    // The range no longer names memory; its resident copies are dropped.
    void release(std::uint32_t token, std::size_t bytes);
    // Before a host transfer reads the range: resident copies with bytes there are materialized.
    void before_read(const void* data, std::size_t size);
    // Before a host transfer writes the range: resident copies there are dropped; partly covered ones keep their other
    // bytes.
    void before_write(const void* data, std::size_t size);
    // Any thread.
    bool resident_in(const void* data, std::size_t size) const;
    GlesDirectStats stats() const;
    const UnreportedWrites& unreported_writes() const;
    // Not running without a builder.
    GlesProgramBuilderStats program_builder() const;
    void build_programs_in_background();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
