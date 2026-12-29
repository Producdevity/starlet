#pragma once

#include "clear_program.hpp"
#include "copy_renderer.hpp"
#include "copy_rules.hpp"
#include "efb_shape.hpp"
#include "efb_surfaces.hpp"
#include "gpu_traits.hpp"
#include "pass_context.hpp"
#include "starlet/gx/gles/direct.hpp"

#include <vector>

namespace starlet::gx::gl {

// Work on the rows below the displayed frame that waits for the strip's next use. Consecutive tiles go side by side
// into a target of their own and share a pass. The strip gets a tile's pixels at its next use, unless a clear or tile
// replaces them first. GL thread.
class EfbStrip {
public:
    EfbStrip(const EfbShape& efb, const CopyRules& rules, EfbSurfaces& surfaces, const GpuTraits& gpu,
             PassContext& passes, CopyRenderer& renderer, ClearProgram& clears)
        : efb_(efb), rules_(rules), surfaces_(surfaces), gpu_(gpu), passes_(passes), renderer_(renderer),
          clears_(clears) {}
    // For constant clears in the EFB's format: starts the pass of the strip's next use.
    void clear(const EfbClear& operation);
    GlesDirect::TilePlace place(const GlesDirect::StripTile& t);
    // Leaves the strip bound if true.
    bool settle();
    bool has_tiles() const { return !tiles_.empty(); }
    bool waits_in(const RasterRect& read) const;

    // Whether every copy reads from a single tile.
    bool tiles_hold(const std::vector<PendingCopy>& copies) const;
    // Such copies wait for each other to share passes.
    void queue(const std::vector<PendingCopy>& copies);
    void render_copies();
    void settle_copy(GLuint texture);
    void destroy();

private:
    // Consecutive tiles go side by side into a target of their own and share a pass. The strip gets a tile's pixels at
    // its next use, unless a clear or tile replaces them first.
    struct Tile {
        RasterRect rectangle;
        int x;
        bool depth;
    };
    static constexpr std::size_t max_clears = 64;
    void create_tile_target();
    void settle_clears();
    void settle_tiles();
    // The newest tile that holds all p reads.
    const Tile* copied_tile(const TextureCopy& p) const;
    const EfbShape& efb_;
    const CopyRules& rules_;
    EfbSurfaces& surfaces_;
    const GpuTraits& gpu_;
    PassContext& passes_;
    CopyRenderer& renderer_;
    ClearProgram& clears_;
    std::vector<EfbClear> waiting_clears_;
    std::vector<Tile> tiles_;         // Those the strip still needs, oldest first, all newer than waiting_clears_.
    std::vector<PendingCopy> copies_; // plan.x is the tile target's column.
    GLuint tile_framebuffer_ = 0, tile_color_ = 0, tile_depth_ = 0, tile_program_ = 0;
    GLint tile_shift_ = -1;
    int tile_column_ = 0;
};
}
